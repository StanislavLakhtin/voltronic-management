/*
 * Inverter node: ESP32 -> SPI -> SC16IS752 -> MAX3232 -> RJ45 of a Voltronic PI30
 * inverter, on both UART channels of the SC16IS752. Every reply goes to the
 * serial console in the format of voltronic_probe/probe.py and, if it is valid,
 * to MQTT as a retained message:
 *
 *   <prefix>/<node>/status        online | offline (last will)
 *   <prefix>/<node>/rssi          Wi-Fi signal level, dBm
 *   <prefix>/<node>/A/status      online | offline: did the inverter on channel A answer this cycle
 *   <prefix>/<node>/A/QPIGS       reply text as the inverter sent it, without '(' and CRC
 *
 * Settings live in idf.py menuconfig, "Voltronic node".
 *
 * Wiring (pins are set in menuconfig):
 *   ESP32 23 MOSI -> WCMCU-752 SI       ESP32 19 MISO <- WCMCU-752 SO
 *   ESP32 18 SCLK -> WCMCU-752 SCLK     ESP32 5  CS   -> WCMCU-752 CS
 *   WCMCU-752 I2C/SPI select to SPI, VCC 3.3 V, RESET pulled high.
 * Per channel (A shown, B the same with TXB/RXB and the second MAX3232 pair):
 *   WCMCU-752 TXA -> MAX3232 T1IN       MAX3232 T1OUT -> RJ45 pin 6 (inverter RX), no resistor
 *   WCMCU-752 RXA <- MAX3232 R1OUT      MAX3232 R1IN  <- RJ45 pin 3 (inverter TX)
 *   MAX3232 GND   -- RJ45 pin 5         RJ45 pin 2 (+12 V) only to the step-down converter.
 *
 *   idf.py set-target esp32 && idf.py menuconfig && idf.py build flash monitor
 */

#include <stdbool.h>
#include <stdio.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "mqtt_link.h"
#include "pi30.h"
#include "sc16is752.h"
#include "wifi.h"

static const char *TAG = "node";

#define CHANNELS 2   /* 0 = A, 1 = B; a channel with nothing on it just answers "no reply" */
#define REPLY_TIMEOUT_MS 3000
#define REPLY_MAX 256
#define SETTINGS_EVERY_CYCLES 360   /* about an hour at 10 s: notice changes made on the panel */

/* Identity and settings: at start and then rarely. */
static const char *const SETTINGS[] = {"QPI", "QMN", "QID", "QVFW", "QPIRI", "QFLAG", "QOPM"};
/* Live state: every cycle. */
static const char *const LIVE[] = {"QMOD", "QPIWS", "QPIGS", "Q1"};

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

static char channel_name(uint8_t channel)
{
    return (char)('A' + channel);
}

/* Prints raw bytes the way probe.py does: text as is, everything else as \xNN. */
static void print_raw(const uint8_t *raw, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (raw[i] >= 0x20 && raw[i] < 0x7F && raw[i] != '\\') {
            putchar(raw[i]);
        } else if (raw[i] == '\r') {
            fputs("\\r", stdout);
        } else {
            printf("\\x%02x", raw[i]);
        }
    }
}

/* Sends one command, prints the outcome, publishes a valid reply; true if the inverter answered. */
static bool ask(const sc16is752_t *chip, uint8_t channel, const char *command)
{
    uint8_t frame[PI30_FRAME_MAX];
    uint8_t raw[REPLY_MAX];
    char text[REPLY_MAX];

    size_t frame_len = pi30_frame(command, frame, sizeof frame);
    sc16is752_clear_rx(chip, channel);
    sc16is752_write(chip, channel, frame, frame_len);
    size_t len = sc16is752_read_until(chip, channel, '\r', raw, sizeof raw, REPLY_TIMEOUT_MS);

    printf("%c %-8s ", channel_name(channel), command);
    if (len == 0) {
        printf("!! no reply\n");
        return false;
    }
    pi30_status_t status = pi30_check(raw, len, text, sizeof text);
    switch (status) {
        case PI30_OK: {
            printf("-> %s\n", text);
            char subtopic[16];
            snprintf(subtopic, sizeof subtopic, "%c/%s", channel_name(channel), command);
            mqtt_link_publish(subtopic, text);
            return true;
        }
        case PI30_NAK:
            printf("-> NAK\n");
            return true;   /* refused, but the inverter is there */
        case PI30_BAD_CRC:
            printf("-> %s   [%s]\n", text, pi30_status_name(status));
            return false;  /* damaged on the line: not worth publishing */
        default:   /* with a jumper on the RS232 side this shows our own frame coming back */
            printf("!! %s: ", pi30_status_name(status));
            print_raw(raw, len);
            putchar('\n');
            return false;
    }
}

/* Asks every command on one channel; true if at least one got an answer. */
static bool ask_channel(const sc16is752_t *chip, uint8_t channel,
                        const char *const *commands, size_t count)
{
    bool answered = false;
    for (size_t i = 0; i < count; i++) {
        answered |= ask(chip, channel, commands[i]);
    }
    return answered;
}

static void publish_signal(void)
{
    int rssi;
    if (wifi_rssi(&rssi)) {
        char text[8];
        snprintf(text, sizeof text, "%d", rssi);
        printf("wifi     -> %s dBm\n", text);
        mqtt_link_publish("rssi", text);
    } else {
        printf("wifi     !! not connected\n");
    }
}

/* A wrong crystal setting is the likeliest reason for silence, so check the clock first. */
static void report_baud(const sc16is752_t *chip, uint8_t channel)
{
    uint32_t real = sc16is752_measure_baud(chip, channel);
    uint32_t xtal = (uint32_t)((uint64_t)CONFIG_NODE_SC16_XTAL_HZ * real / PI30_BAUD);
    if (real == 0) {
        ESP_LOGE(TAG, "%c: baud measurement failed: transmitter never emptied", channel_name(channel));
    } else if (real > PI30_BAUD * 105 / 100 || real < PI30_BAUD * 95 / 100) {
        ESP_LOGE(TAG, "%c: measured %lu baud instead of %d: the crystal is about %lu Hz, "
                      "set it in menuconfig", channel_name(channel),
                 (unsigned long)real, PI30_BAUD, (unsigned long)xtal);
    } else {
        ESP_LOGI(TAG, "%c: measured %lu baud, crystal setting %d Hz is right",
                 channel_name(channel), (unsigned long)real, CONFIG_NODE_SC16_XTAL_HZ);
    }
}

void app_main(void)
{
    sc16is752_t chip;
    const sc16is752_config_t config = {
        .host = SPI3_HOST,   /* VSPI: pins 23, 19, 18 */
        .mosi = CONFIG_NODE_SPI_PIN_MOSI,
        .miso = CONFIG_NODE_SPI_PIN_MISO,
        .sclk = CONFIG_NODE_SPI_PIN_SCLK,
        .cs = CONFIG_NODE_SPI_PIN_CS,
        .xtal_hz = CONFIG_NODE_SC16_XTAL_HZ,
    };
    if (sc16is752_open(&chip, &config) != ESP_OK) {
        ESP_LOGE(TAG, "SC16IS752 not ready, stopping");
        return;
    }
    for (uint8_t channel = 0; channel < CHANNELS; channel++) {
        if (sc16is752_set_baud(&chip, channel, PI30_BAUD) != ESP_OK) {
            ESP_LOGE(TAG, "%c: cannot set %d baud, stopping", channel_name(channel), PI30_BAUD);
            return;
        }
        report_baud(&chip, channel);
    }

    /* Without a network the node still polls and prints: the bench works on its own. */
    if (wifi_start(CONFIG_NODE_NAME) == ESP_OK) {
        mqtt_link_start(CONFIG_NODE_NAME);
    }

    for (unsigned cycle = 0;; cycle++) {
        printf("\n== cycle %u\n", cycle);
        for (uint8_t channel = 0; channel < CHANNELS; channel++) {
            if (cycle % SETTINGS_EVERY_CYCLES == 0) {
                ask_channel(&chip, channel, SETTINGS, COUNT(SETTINGS));
            }
            bool alive = ask_channel(&chip, channel, LIVE, COUNT(LIVE));
            char subtopic[] = "?/status";
            subtopic[0] = channel_name(channel);
            mqtt_link_publish(subtopic, alive ? "online" : "offline");
        }
        publish_signal();
        vTaskDelay(pdMS_TO_TICKS(CONFIG_NODE_POLL_PERIOD_S * 1000));
    }
}
