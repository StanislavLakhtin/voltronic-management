#include "mqtt_link.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "discovery.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "link_health.h"
#include "mqtt_client.h"

static const char *TAG = "mqtt";

#define TOPIC_MAX 96
#define MESSAGE_MAX 256   /* the commands and addresses the node listens to are short */
/*
 * The outbox holds only what is queued inside the connect handler: the online
 * status and the whole Home Assistant description, about 6 KB per port (19 KB
 * for three). Readings never go there: see mqtt_link_publish.
 */
#define OUTBOX_LIMIT_BYTES (48 * 1024)
/*
 * Every message the node sends fits the client's outgoing buffer whole: the
 * largest is a Home Assistant description, then a console chunk of 1 KB. The
 * MQTT library of ESP-IDF 5.5.3 has a fault in its split sending: after it
 * queues a message larger than the buffer, the next message sent at once is
 * followed by stray bytes from memory, and the broker drops the node for a
 * malformed packet. With nothing ever split, that path is never taken.
 * The 256 bytes are room for the topic and the packet's own header.
 */
#define OUT_BUFFER_BYTES (DISCOVERY_PAYLOAD_MAX + 256)
_Static_assert(TOPIC_MAX + 32 < 256, "a topic must fit the room left beside the largest payload");
/*
 * Seconds of silence after which the broker counts the node gone and sends its
 * last will, at one and a half times this: 30 s after a power cut, not the
 * library's 3 minutes, during which Home Assistant would show the last values.
 */
#define KEEPALIVE_S 20

static esp_mqtt_client_handle_t client;
static mqtt_link_events_t events;
static volatile bool connected;
static volatile bool hushed;   /* rescue: only the essential messages go out */
static int64_t connected_at;   /* esp_timer time of the present link; MQTT task only */
static esp_timer_handle_t held_timer;
static char base[TOPIC_MAX];             /* <prefix>/<node> */
static char status_topic[TOPIC_MAX + sizeof "/status"];

/* Hands a short, whole message to the hook as two strings. */
static void deliver(const esp_mqtt_event_t *event)
{
    if (events.on_message == NULL || event->current_data_offset != 0 || event->data_len != event->total_data_len) {
        return;   /* longer than one piece: nothing the node listens to is that long */
    }
    char topic[TOPIC_MAX];
    char payload[MESSAGE_MAX];
    if (event->topic_len >= (int)sizeof topic || event->data_len >= (int)sizeof payload) {
        ESP_LOGW(TAG, "message too long, ignored");
        return;
    }
    memcpy(topic, event->topic, event->topic_len);
    topic[event->topic_len] = '\0';
    memcpy(payload, event->data, event->data_len);
    payload[event->data_len] = '\0';
    events.on_message(topic, payload);
}

static void on_event(void *arg, esp_event_base_t event_base, int32_t id, void *data)
{
    switch ((esp_mqtt_event_id_t)id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "connected to broker");
            connected = true;
            connected_at = esp_timer_get_time();
            esp_timer_start_once(held_timer, LINK_HELD_US);
            esp_mqtt_client_enqueue(client, status_topic, "online", 0, 1, 1, true);
            if (events.on_connect != NULL) {
                events.on_connect();
            }
            break;
        case MQTT_EVENT_DISCONNECTED: {
            esp_timer_stop(held_timer);
            if (!connected) {
                break;   /* the attempt failed before the broker answered: no link has ended */
            }
            connected = false;
            int64_t held_us = esp_timer_get_time() - connected_at;
            ESP_LOGW(TAG, "broker lost after %.1f s, readings are not sent until it is back", held_us / 1e6);
            if (events.on_drop != NULL) {
                events.on_drop(held_us);
            }
            break;
        }
        case MQTT_EVENT_DATA:
            deliver(data);
            break;
        case MQTT_EVENT_ERROR: {
            /* Only codes: the error event may carry broker text, never print it whole. */
            const esp_mqtt_event_t *event = data;
            ESP_LOGW(TAG, "error type %d, connect return code %d",
                     event->error_handle->error_type, event->error_handle->connect_return_code);
            break;
        }
        default:
            break;
    }
}

static void link_held(void *arg)
{
    ESP_LOGI(TAG, "the link has held %lld s", LINK_HELD_US / 1000000);
    if (events.on_held != NULL) {
        events.on_held();
    }
}

esp_err_t mqtt_link_start(const settings_t *settings, const mqtt_link_events_t *link_events)
{
    const char *prefix = CONFIG_NODE_MQTT_TOPIC_PREFIX;
    if (prefix[0] == '\0' || strspn(prefix, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != strlen(prefix)) {
        ESP_LOGE(TAG, "topic prefix may hold only letters, digits, '-' and '_'");
        return ESP_ERR_INVALID_ARG;
    }
    events = *link_events;
    const esp_timer_create_args_t held = {.callback = link_held, .name = "link held"};
    if (esp_timer_create(&held, &held_timer) != ESP_OK) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(base, sizeof base, "%s/%s", prefix, settings->name);
    snprintf(status_topic, sizeof status_topic, "%s/status", base);

    const esp_mqtt_client_config_t config = {
        .broker.address.uri = settings->mqtt_uri,
        .credentials.username = settings->name,
        .credentials.client_id = settings->name,
        .credentials.authentication.password = settings->mqtt_password,
        .session.last_will = {
            .topic = status_topic,
            .msg = "offline",
            .qos = 1,
            .retain = 1,
        },
        .session.keepalive = KEEPALIVE_S,
        .outbox.limit = OUTBOX_LIMIT_BYTES,
        .buffer.out_size = OUT_BUFFER_BYTES,
    };
    client = esp_mqtt_client_init(&config);   /* copies the strings */
    if (client == NULL) {
        ESP_LOGE(TAG, "client not created: check mqtt_uri in the node's settings");
        return ESP_ERR_INVALID_ARG;
    }
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, on_event, NULL);
    return esp_mqtt_client_start(client);   /* connects and reconnects on its own */
}

const char *mqtt_link_base(void)
{
    return base;
}

bool mqtt_link_connected(void)
{
    return connected;
}

void mqtt_link_subscribe(const char *topic)
{
    if (esp_mqtt_client_subscribe(client, topic, 1) < 0) {
        ESP_LOGW(TAG, "cannot subscribe to %s", topic);
    }
}

/*
 * Sent at once from the caller's task, never through the outbox. The library's
 * own task takes one queued message per pass and then waits up to a second for
 * the broker, which answers nothing to QoS 0: about one message a second, less
 * than three busy ports produce, and the rest expire unsent. Without a broker a
 * reading is dropped: the next cycle brings a fresh one, and a stale one sent
 * late could overwrite it.
 */
void mqtt_link_publish_essential(const char *subtopic, const char *payload)
{
    if (client == NULL || !connected) {   /* the console still shows everything */
        return;
    }
    char topic[TOPIC_MAX + 32];
    snprintf(topic, sizeof topic, "%s/%s", base, subtopic);
    esp_mqtt_client_publish(client, topic, payload, 0, 0, 1);
}

void mqtt_link_publish(const char *subtopic, const char *payload)
{
    if (!hushed) {
        mqtt_link_publish_essential(subtopic, payload);
    }
}

void mqtt_link_hush(void)
{
    hushed = true;
}

void mqtt_link_publish_config(const char *topic, const char *payload)
{
    if (client == NULL || hushed) {
        return;
    }
    if (esp_mqtt_client_enqueue(client, topic, payload, 0, 1, 1, true) < 0) {
        ESP_LOGW(TAG, "outbox full, dropped %s", topic);
    }
}

bool mqtt_link_send(const char *subtopic, const char *data, size_t len)
{
    if (client == NULL || !connected || hushed) {
        return false;
    }
    char topic[TOPIC_MAX + 32];
    snprintf(topic, sizeof topic, "%s/%s", base, subtopic);
    return esp_mqtt_client_publish(client, topic, data, (int)len, 0, 0) >= 0;
}
