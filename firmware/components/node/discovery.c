#include "discovery.h"

#include <stdarg.h>
#include <stdio.h>

#include "esp_log.h"
#include "mqtt_link.h"

static const char *TAG = "discovery";

void discovery_add(discovery_payload_t *p, const char *format, ...)
{
    if (p->len >= sizeof p->buf) {
        return;
    }
    va_list args;
    va_start(args, format);
    int n = vsnprintf(p->buf + p->len, sizeof p->buf - p->len, format, args);
    va_end(args);
    p->len = n < 0 ? sizeof p->buf : p->len + (size_t)n;
}

void discovery_publish(const char *node_name, const char *object, const discovery_payload_t *p)
{
    if (p->len >= sizeof p->buf) {
        ESP_LOGE(TAG, "%s: description longer than %d bytes, not sent", object, DISCOVERY_PAYLOAD_MAX);
        return;
    }
    char topic[128];
    snprintf(topic, sizeof topic, "homeassistant/device/%s/%s/config", node_name, object);
    mqtt_link_publish_config(topic, p->buf);
}
