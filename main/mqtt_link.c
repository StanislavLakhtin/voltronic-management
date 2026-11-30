#include "mqtt_link.h"

#include <stdio.h>

#include "esp_log.h"
#include "mqtt_client.h"

static const char *TAG = "mqtt";

#define TOPIC_MAX 96
#define OUTBOX_LIMIT_BYTES (16 * 1024)   /* a few minutes of replies; older ones expire anyway */

static esp_mqtt_client_handle_t client;
static char base[TOPIC_MAX];             /* <prefix>/<node> */
static char status_topic[TOPIC_MAX + sizeof "/status"];

static void on_event(void *arg, esp_event_base_t event_base, int32_t id, void *data)
{
    switch ((esp_mqtt_event_id_t)id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "connected to broker");
            esp_mqtt_client_enqueue(client, status_topic, "online", 0, 1, 1, true);
            break;
        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "broker lost, replies wait in the outbox");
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

esp_err_t mqtt_link_start(const char *node_name)
{
    snprintf(base, sizeof base, "%s/%s", CONFIG_NODE_MQTT_TOPIC_PREFIX, node_name);
    snprintf(status_topic, sizeof status_topic, "%s/status", base);

    const esp_mqtt_client_config_t config = {
        .broker.address.uri = CONFIG_NODE_MQTT_URI,
        .credentials.username = CONFIG_NODE_MQTT_USERNAME,
        .credentials.client_id = node_name,
        .credentials.authentication.password = CONFIG_NODE_MQTT_PASSWORD,
        .session.last_will = {
            .topic = status_topic,
            .msg = "offline",
            .qos = 1,
            .retain = 1,
        },
        .outbox.limit = OUTBOX_LIMIT_BYTES,
    };
    client = esp_mqtt_client_init(&config);
    if (client == NULL) {
        ESP_LOGE(TAG, "client not created: check the broker URI in menuconfig");
        return ESP_ERR_INVALID_ARG;
    }
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, on_event, NULL);
    return esp_mqtt_client_start(client);   /* connects and reconnects on its own */
}

void mqtt_link_publish(const char *subtopic, const char *payload)
{
    if (client == NULL) {   /* no broker configured: the console still shows everything */
        return;
    }
    char topic[TOPIC_MAX + 32];
    snprintf(topic, sizeof topic, "%s/%s", base, subtopic);
    if (esp_mqtt_client_enqueue(client, topic, payload, 0, 0, 1, true) < 0) {
        ESP_LOGW(TAG, "outbox full, dropped %s", topic);
    }
}
