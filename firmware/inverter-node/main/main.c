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
 * The node's name, network and passwords live in its own memory, written once
 * by tools/provision.sh; what is the same for every node is in idf.py menuconfig,
 * "Voltronic node". Wiring: WIRING.md.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif_ip_addr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "firmware.h"
#include "ha_discovery.h"
#include "mqtt_link.h"
#include "pi30.h"
#include "port.h"
#include "remote_console.h"
#include "sc16is752.h"
#include "settings.h"
#include "wifi.h"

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

/* Identity and settings: at start and then rarely. */
static const char *const SETTINGS[] = {"QPI", "QMN", "QID", "QVFW", "QPIRI", "QFLAG", "QOPM"};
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
 * Sends one command, prints the outcome, publishes a valid reply; true if the
 * inverter answered. Ports are polled from their own tasks, so the console line
 * is put together first and printed in one call: lines of two ports never mix.
 */
static bool ask(const port_t *port, const char *command)
{
    uint8_t frame[PI30_FRAME_MAX];
    uint8_t raw[REPLY_MAX];
    char text[REPLY_MAX];
    char shown[REPLY_MAX * 4 + 1];   /* raw bytes escaped: up to four characters each, then the end */

    size_t frame_len = pi30_frame(command, frame, sizeof frame);
    port->ops->clear_rx(port);
    port->ops->write(port, frame, frame_len);
    size_t len = port->ops->read_until(port, '\r', raw, sizeof raw, REPLY_TIMEOUT_MS);

    if (len == 0) {
        printf("%c %-8s !! no reply\n", port->name, command);
        return false;
    }
    pi30_status_t status = pi30_check(raw, len, text, sizeof text);
    switch (status) {
        case PI30_OK: {
            printf("%c %-8s -> %s\n", port->name, command, text);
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
            return true;   /* refused, but the inverter is there */
        case PI30_BAD_CRC:
            printf("%c %-8s -> %s   [%s]\n", port->name, command, text, pi30_status_name(status));
            return false;  /* damaged on the line: not worth publishing */
        default:   /* with a jumper on the RS232 side this shows our own frame coming back */
            escape(shown, sizeof shown, raw, len);
            printf("%c %-8s !! %s: %s\n", port->name, command, pi30_status_name(status), shown);
            return false;
    }
}

/* Asks every command on one port; true if at least one got an answer. */
static bool ask_port(const port_t *port, const char *const *commands, size_t count)
{
    bool answered = false;
    for (size_t i = 0; i < count; i++) {
        answered |= ask(port, commands[i]);
    }
    return answered;
}

/* Copies text into a JSON string body, putting '?' for what would need escaping. */
static void json_safe(char *out, size_t size, const char *in)
{
    size_t i = 0;
    for (; in[i] != '\0' && i + 1 < size; i++) {
        bool plain = (unsigned char)in[i] >= 0x20 && in[i] != '"' && in[i] != '\\';
        out[i] = plain ? in[i] : '?';
    }
    out[i] = '\0';
}

/* The node's own link, one JSON message per period; null where nothing was measured. */
static void publish_wifi(void)
{
    wifi_report_t r;
    if (!wifi_report(&r)) {
        printf("wifi     !! not connected\n");
        return;
    }
    char loss[8] = "null";
    char reply_ms[12] = "null";
    if (r.pings > 0) {
        snprintf(loss, sizeof loss, "%" PRIu32, 100 * (r.pings - r.replies) / r.pings);
    }
    if (r.replies > 0) {
        snprintf(reply_ms, sizeof reply_ms, "%" PRIu32, r.reply_ms_sum / r.replies);
    }
    char ssid[sizeof r.ssid];
    json_safe(ssid, sizeof ssid, r.ssid);

    char text[320];
    snprintf(text, sizeof text,
             "{\"rssi\":%d,\"loss\":%s,\"reply_ms\":%s,\"disconnects\":%" PRIu32 ","
             "\"ssid\":\"%s\",\"bssid\":\"" MACSTR "\",\"channel\":%u,"
             "\"ip\":\"" IPSTR "\",\"mac\":\"" MACSTR "\"}",
             r.rssi, loss, reply_ms, r.disconnects, ssid, MAC2STR(r.bssid), r.channel,
             IP2STR(&r.ip), MAC2STR(r.mac));
    printf("wifi     -> %s\n", text);
    mqtt_link_publish("wifi", text);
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

static settings_t settings;

static void on_connect(void)
{
    firmware_on_connect();
    ha_discovery_announce(settings.name, port_names);
}

static void on_message(const char *topic, const char *payload)
{
    firmware_on_message(topic, payload);
}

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
    char status_topic[] = "?/status";
    status_topic[0] = port->name;

    TickType_t wake = xTaskGetTickCount();
    for (unsigned cycle = 0;; cycle++) {
        if (cycle % SETTINGS_EVERY_CYCLES == 0) {
            ask_port(port, SETTINGS, COUNT(SETTINGS));
        }
        bool alive = ask_port(port, LIVE, COUNT(LIVE));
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
    remote_console_start();
    firmware_start();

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
    if (settings_load(&settings) == ESP_OK && wifi_start(&settings) == ESP_OK) {
        mqtt_link_start(&settings, on_connect, on_message);
    }

    for (size_t i = 0; i < port_count; i++) {
        char name[] = "poll ?";
        name[5] = ports[i].name;
        if (xTaskCreate(poll_port, name, POLL_STACK, &ports[i], POLL_PRIORITY, NULL) != pdPASS) {
            ESP_LOGE(TAG, "port %c is not polled: no memory for its task", ports[i].name);
        }
    }

    /* What is left for this task: the node's own link, on the same period,
     * first reported one period after start, when Wi-Fi has had time to join. */
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        wait_period(&wake);
        publish_wifi();
    }
}
