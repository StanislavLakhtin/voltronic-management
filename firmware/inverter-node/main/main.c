/*
 * Inverter node: one ESP32 polls three Voltronic PI30 inverters, each through
 * its own RS232 port and in its own task, so a silent inverter slows down no
 * other. Ports A and B are the two channels of the SC16IS752
 * (WCMCU-752 board, over SPI), port C is the ESP32's own UART2. Every reply goes
 * to the serial console in the format of voltronic_probe/probe.py and, if it is
 * valid, to MQTT as a retained message:
 *
 *   <prefix>/<node>/status        online | offline (last will)
 *   <prefix>/<node>/wifi          the node's link as JSON: signal, packet loss to the
 *                                 gateway, disconnects, network, addresses
 *   <prefix>/<node>/A/status      online | offline: did the inverter on port A answer this cycle
 *   <prefix>/<node>/A/QPIGS       reply text as the inverter sent it, without '(' and CRC
 *   <prefix>/<node>/A/warnings    the QPIWS reply decoded: {"warnings":["Battery low", …]}
 *   <prefix>/<node>/log           everything the console prints, see remote_console.h
 *   <prefix>/<node>/firmware      installed version and update progress, see firmware.h
 *   homeassistant/device/<node>/… sensor descriptions for Home Assistant, see ha_discovery.c
 *
 * Settings, the network, the log, updates and the node's own link come from the
 * shared component firmware/components/node (node.h); this file adds only the
 * inverters. What is the same for every inverter node is in idf.py menuconfig,
 * "Inverter node". Wiring: hardware/inverter-node.md.
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "ha_discovery.h"
#include "mqtt_link.h"
#include "node.h"
#include "pi30.h"
#include "port.h"
#include "sc16is752.h"

static const char *TAG = "node";

#define SC16_CHANNELS 2   /* SC16IS752 channels 0 and 1 become ports A and B */
#define REPLY_TIMEOUT_MS 3000
#define REPLY_MAX 256
#define SETTINGS_EVERY_CYCLES 360   /* about an hour at 10 s: notice changes made on the panel */
#define POLL_STACK 8192             /* ask() holds a reply three ways: raw, as text, escaped, and
                                       a good reply is published from here, warnings and all.
                                       6 KB left 2.4 KB on silent ports with no broker, a path
                                       about 1 KB shallower than a good reply; 8 KB costs 6 KB of
                                       the heap's 280 for three ports */
#define POLL_PRIORITY 1             /* as app_main: the ports mostly wait for the inverters */

/*
 * Identity and settings: at start and then rarely. QPIGS2 (second PV input of
 * the dual-MPPT MAX II models: current, voltage, power) is asked here to find
 * out which of our inverters answer it: the first poll got silence, but maybe
 * from inverters with one PV input. Silence costs one timeout an hour here,
 * not one every cycle.
 */
static const char *const SETTINGS[] = {"QPI", "QMN", "QID", "QVFW", "QPIRI", "QFLAG", "QOPM", "QPIGS2"};
/* Live state: every cycle. */
static const char *const LIVE[] = {"QMOD", "QPIWS", "QPIGS", "Q1"};

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

/* Writes raw bytes the way probe.py prints them: text as is, everything else as \xNN. */
static void escape(char *out, size_t size, const uint8_t *raw, size_t len)
{
    size_t n = 0;
    for (size_t i = 0; i < len && n + 5 <= size; i++) {
        if (raw[i] >= 0x20 && raw[i] < 0x7F && raw[i] != '\\') {
            out[n++] = (char)raw[i];
        } else {
            n += (size_t)snprintf(out + n, size - n, raw[i] == '\r' ? "\\r" : "\\x%02x", raw[i]);
        }
    }
    out[n] = '\0';
}

/* The warnings raised in a QPIWS reply, by name; an empty list when all is well. */
static void publish_warnings(char port, const char *qpiws)
{
    const char *names[32];
    size_t count = pi30_warnings(qpiws, names, COUNT(names));

    char json[1024];   /* every name at once fits with room to spare */
    size_t len = (size_t)snprintf(json, sizeof json, "{\"warnings\":[");
    for (size_t i = 0; i < count && len < sizeof json; i++) {
        len += (size_t)snprintf(json + len, sizeof json - len, "%s\"%s\"", i == 0 ? "" : ",", names[i]);
    }
    if (len < sizeof json) {
        snprintf(json + len, sizeof json - len, "]}");
    }
    char subtopic[16];
    snprintf(subtopic, sizeof subtopic, "%c/warnings", port);
    mqtt_link_publish(subtopic, json);
}

/*
 * Sends one command and prints the outcome; true if the inverter answered. A
 * valid reply is left in text (otherwise text is empty) and published, unless
 * hold says it cannot be believed yet. Ports are polled from their own tasks,
 * so the console line is put together first and printed in one call: lines of
 * two ports never mix.
 */
static bool ask(const port_t *port, const char *command, bool hold, char text[REPLY_MAX])
{
    uint8_t frame[PI30_FRAME_MAX];
    uint8_t raw[REPLY_MAX];
    char shown[REPLY_MAX * 4 + 1];   /* raw bytes escaped: up to four characters each, then the end */

    text[0] = '\0';
    size_t frame_len = pi30_frame(command, frame, sizeof frame);
    port->ops->clear_rx(port);
    port->ops->write(port, frame, frame_len);
    size_t len = port->ops->read_until(port, '\r', raw, sizeof raw, REPLY_TIMEOUT_MS);

    if (len == 0) {
        printf("%c %-8s !! no reply\n", port->name, command);
        return false;
    }
    pi30_status_t status = pi30_check(raw, len, text, REPLY_MAX);
    switch (status) {
        case PI30_OK: {
            printf("%c %-8s -> %s%s\n", port->name, command, text, hold ? "   [held: starting up]" : "");
            if (hold) {
                return true;
            }
            char subtopic[16];
            snprintf(subtopic, sizeof subtopic, "%c/%s", port->name, command);
            mqtt_link_publish(subtopic, text);
            if (strcmp(command, "QPIWS") == 0) {
                publish_warnings(port->name, text);
            }
            return true;
        }
        case PI30_NAK:
            printf("%c %-8s -> NAK\n", port->name, command);
            text[0] = '\0';
            return true;   /* refused, but the inverter is there */
        case PI30_BAD_CRC:
            printf("%c %-8s -> %s   [%s]\n", port->name, command, text, pi30_status_name(status));
            text[0] = '\0';
            return false;  /* damaged on the line: not worth publishing */
        default:   /* with a jumper on the RS232 side this shows our own frame coming back */
            escape(shown, sizeof shown, raw, len);
            printf("%c %-8s !! %s: %s\n", port->name, command, pi30_status_name(status), shown);
            text[0] = '\0';
            return false;
    }
}

/* Asks every command on one port; true if at least one got an answer. */
static bool ask_port(const port_t *port, const char *const *commands, size_t count)
{
    char text[REPLY_MAX];
    bool answered = false;
    for (size_t i = 0; i < count; i++) {
        answered |= ask(port, commands[i], false, text);
    }
    return answered;
}

/*
 * An inverter that is starting up reports nonsense for a while: at dawn the
 * GD11048MHB came out of Standby into Battery mode claiming 80 % charge for
 * two and a half minutes, then said 22 %, and showed 90 % again during a later
 * Power on. So its measurements (QPIGS, Q1) are held back for
 * CONFIG_NODE_WARMUP_S after it is seen starting: in Power on, or running right
 * after it was stopped (silent, Standby, Shutdown, Fault). Its mode and warnings
 * still go out at once: they are what tells how the start goes. An inverter
 * found already running when the node starts is believed at once, so an update
 * or a restart of the node costs no readings.
 */
typedef enum { RUN_UNKNOWN, RUN_STOPPED, RUN_RUNNING } run_state_t;

typedef struct {
    const port_t *port;
    run_state_t state;
    int64_t trusted_from_us;   /* esp_timer time; measurements before it are held */
} inverter_t;

/* mode: the QMOD letter, or '\0' when the inverter did not answer at all. */
static void note_mode(inverter_t *inv, char mode)
{
    bool stopped = mode == '\0' || mode == 'S' || mode == 'D' || mode == 'F';
    bool starting = mode == 'P' || (!stopped && inv->state == RUN_STOPPED);
    if (starting) {
        inv->trusted_from_us = esp_timer_get_time() + (int64_t)CONFIG_NODE_WARMUP_S * 1000000;
        ESP_LOGI(TAG, "%c: starting up (mode %c), measurements held for %d s",
                 inv->port->name, mode, CONFIG_NODE_WARMUP_S);
    }
    inv->state = stopped || mode == 'P' ? RUN_STOPPED : RUN_RUNNING;
}

static bool is_measurement(const char *command)
{
    return strcmp(command, "QPIGS") == 0 || strcmp(command, "Q1") == 0;
}

/* One live cycle: QMOD comes first, so the mode is known before the measurements. */
static bool ask_live(inverter_t *inv)
{
    char text[REPLY_MAX];
    bool answered = false;
    for (size_t i = 0; i < COUNT(LIVE); i++) {
        bool hold = is_measurement(LIVE[i]) && esp_timer_get_time() < inv->trusted_from_us;
        answered |= ask(inv->port, LIVE[i], hold, text);
        if (strcmp(LIVE[i], "QMOD") == 0 && text[0] != '\0') {
            note_mode(inv, text[0]);
        }
    }
    if (!answered) {
        note_mode(inv, '\0');
    }
    return answered;
}

/* A wrong crystal setting is the likeliest reason for silence, so check the clock first. */
static void report_baud(const sc16is752_t *chip, uint8_t channel)
{
    uint32_t real = sc16is752_measure_baud(chip, channel);
    uint32_t xtal = (uint32_t)((uint64_t)CONFIG_NODE_SC16_XTAL_HZ * real / PI30_BAUD);
    if (real == 0) {
        ESP_LOGE(TAG, "%c: baud measurement failed: transmitter never emptied", (char)('A' + channel));
    } else if (real > PI30_BAUD * 105 / 100 || real < PI30_BAUD * 95 / 100) {
        ESP_LOGE(TAG, "%c: measured %lu baud instead of %d: the crystal is about %lu Hz, "
                      "set it in menuconfig", (char)('A' + channel),
                 (unsigned long)real, PI30_BAUD, (unsigned long)xtal);
    } else {
        ESP_LOGI(TAG, "%c: measured %lu baud, crystal setting %d Hz is right",
                 (char)('A' + channel), (unsigned long)real, CONFIG_NODE_SC16_XTAL_HZ);
    }
}

#define PORTS (SC16_CHANNELS + 1)
static port_t ports[PORTS];
static size_t port_count;            /* the ports that opened */
static char port_names[PORTS + 1];   /* "ABC": what Home Assistant gets told about */

static void on_connect(const char *node_name)
{
    ha_discovery_announce(node_name, port_names);
}

static const node_role_t ROLE = {
    .name = "inverter-node",
    .model = "Inverter monitor",
    .on_connect = on_connect,
};

/*
 * Sleeps until one period after the last wake. A cycle that ran longer than the
 * period (a silent port waits out every timeout) starts the next one at once,
 * without a burst of cycles to catch up.
 */
static void wait_period(TickType_t *wake)
{
    if (xTaskDelayUntil(wake, pdMS_TO_TICKS(CONFIG_NODE_POLL_PERIOD_S * 1000)) == pdFALSE) {
        *wake = xTaskGetTickCount();
    }
}

/* One inverter, polled in its own task: a silent port delays nobody but itself. */
static void poll_port(void *arg)
{
    const port_t *port = arg;
    inverter_t inverter = {.port = port, .state = RUN_UNKNOWN};
    char status_topic[] = "?/status";
    status_topic[0] = port->name;

    TickType_t wake = xTaskGetTickCount();
    for (unsigned cycle = 0;; cycle++) {
        if (cycle % SETTINGS_EVERY_CYCLES == 0) {
            ask_port(port, SETTINGS, COUNT(SETTINGS));
        }
        bool alive = ask_live(&inverter);
        mqtt_link_publish(status_topic, alive ? "online" : "offline");
        /* The first cycle asks everything: the deepest the stack goes, but only if the
         * inverter answers and the broker is up, since a silent port publishes nothing. */
        if (cycle == 0) {
            ESP_LOGI(TAG, "%c: %u bytes of stack left of %d", port->name,
                     (unsigned)uxTaskGetStackHighWaterMark(NULL), POLL_STACK);
        }
        wait_period(&wake);
    }
}

/* Ports A and B: the SC16IS752 channels; a wrong crystal shows up in the measured baud rate. */
static esp_err_t open_sc16(sc16is752_t *chip)
{
    const sc16is752_config_t config = {
        .host = SPI3_HOST,   /* VSPI: pins 23, 19, 18 */
        .mosi = CONFIG_NODE_SPI_PIN_MOSI,
        .miso = CONFIG_NODE_SPI_PIN_MISO,
        .sclk = CONFIG_NODE_SPI_PIN_SCLK,
        .cs = CONFIG_NODE_SPI_PIN_CS,
        .xtal_hz = CONFIG_NODE_SC16_XTAL_HZ,
    };
    ESP_RETURN_ON_ERROR(sc16is752_open(chip, &config), TAG, "SC16IS752 not ready");
    for (uint8_t channel = 0; channel < SC16_CHANNELS; channel++) {
        ESP_RETURN_ON_ERROR(sc16is752_set_baud(chip, channel, PI30_BAUD), TAG, "baud rate");
        report_baud(chip, channel);
        ports[port_count++] = port_sc16is752((char)('A' + channel), chip, channel);
    }
    return ESP_OK;
}

void app_main(void)
{
    node_begin(&ROLE);

    static sc16is752_t chip;   /* the ports keep a pointer to it */
    if (open_sc16(&chip) != ESP_OK) {
        ESP_LOGE(TAG, "ports A and B are not working");
    }
    if (port_uart_open(&ports[port_count], 'C', UART_NUM_2, CONFIG_NODE_PORT_C_PIN_TX,
                       CONFIG_NODE_PORT_C_PIN_RX, PI30_BAUD) == ESP_OK) {
        port_count++;
    } else {
        ESP_LOGE(TAG, "port C is not working");
    }
    for (size_t i = 0; i < port_count; i++) {
        port_names[i] = ports[i].name;
    }

    /* A broken port does not stop the network: the node stays reachable for its log and an update. */
    node_connect();

    for (size_t i = 0; i < port_count; i++) {
        char name[] = "poll ?";
        name[5] = ports[i].name;
        if (xTaskCreate(poll_port, name, POLL_STACK, &ports[i], POLL_PRIORITY, NULL) != pdPASS) {
            ESP_LOGE(TAG, "port %c is not polled: no memory for its task", ports[i].name);
        }
    }
}
