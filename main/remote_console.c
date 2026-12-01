#include "remote_console.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/reent.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mqtt_link.h"

#define RING_SIZE (8 * 1024)
#define CHUNK_MAX 1024          /* one MQTT message: whole lines up to this size */
#define SEND_PERIOD_MS 1000

/* The newest RING_SIZE bytes printed; writers from any task, one reader. */
static char ring[RING_SIZE];
static size_t ring_start, ring_len;
static portMUX_TYPE ring_lock = portMUX_INITIALIZER_UNLOCKED;

static FILE *usb;    /* the console as it was */
static FILE *both;   /* what everyone prints to now */

static void keep(const char *data, size_t len)
{
    taskENTER_CRITICAL(&ring_lock);
    for (size_t i = 0; i < len; i++) {
        ring[(ring_start + ring_len) % RING_SIZE] = data[i];
        if (ring_len < RING_SIZE) {
            ring_len++;
        } else {
            ring_start = (ring_start + 1) % RING_SIZE;   /* the oldest byte gives way */
        }
    }
    taskEXIT_CRITICAL(&ring_lock);
}

/*
 * Takes whole lines, at most size bytes, out of the ring; a line longer than
 * size goes in pieces. Returns 0 while only an unfinished line waits.
 */
static size_t take_lines(char *out, size_t size)
{
    taskENTER_CRITICAL(&ring_lock);
    size_t len = ring_len < size ? ring_len : size;
    for (size_t i = 0; i < len; i++) {
        out[i] = ring[(ring_start + i) % RING_SIZE];
    }
    size_t whole = len;
    while (whole > 0 && out[whole - 1] != '\n') {
        whole--;
    }
    if (whole == 0 && ring_len >= size) {
        whole = len;
    }
    ring_start = (ring_start + whole) % RING_SIZE;
    ring_len -= whole;
    taskEXIT_CRITICAL(&ring_lock);
    return whole;
}

static int write_both(void *cookie, const char *data, int len)
{
    fwrite(data, 1, (size_t)len, usb);
    fflush(usb);
    keep(data, (size_t)len);
    return len;
}

static int log_to_both(const char *format, va_list args)
{
    return vfprintf(both, format, args);
}

/* Never prints: whatever it printed would come back to it to be sent. */
static void relay(void *arg)
{
    static char chunk[CHUNK_MAX];
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(SEND_PERIOD_MS));
        size_t len;
        while (mqtt_link_connected() && (len = take_lines(chunk, sizeof chunk)) > 0) {
            mqtt_link_send("log", chunk, len);
        }
    }
}

void remote_console_start(void)
{
    usb = stdout;
    both = funopen(NULL, NULL, write_both, NULL, NULL);
    if (both == NULL) {
        return;   /* the USB console keeps working alone */
    }
    setvbuf(both, NULL, _IOLBF, 256);
    /*
     * The same stream for this task and every task created from now on. They
     * must match: a task that ends with a stream other than the shared one
     * gets it closed.
     */
    stdout = both;
    _REENT_STDOUT(_GLOBAL_REENT) = both;
    esp_log_set_vprintf(log_to_both); /* the system log of every task, older ones included */
    xTaskCreate(relay, "console relay", 3072, NULL, 2, NULL);
}
