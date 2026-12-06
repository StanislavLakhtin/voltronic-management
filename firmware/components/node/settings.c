#include "settings.h"

#include <stdbool.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "settings";

/* Safe as a host name, a topic level, an MQTT user and inside JSON without escaping. */
static bool name_is_plain(const char *name)
{
    size_t len = strlen(name);
    return len > 0 && strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == len;
}

/* Reads one string; a missing optional one stays empty. */
static esp_err_t read_text(nvs_handle_t nvs, const char *key, char *value, size_t size, bool required)
{
    value[0] = '\0';
    esp_err_t err = nvs_get_str(nvs, key, value, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND && !required) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "\"%s\": %s", key, esp_err_to_name(err));   /* the key, never the value */
    }
    return err;
}

esp_err_t settings_load(settings_t *s)
{
    *s = (settings_t){0};
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        /* Not erased: that would only turn a readable problem into a silent loss. */
        ESP_LOGE(TAG, "memory unreadable (%s): write the settings again with tools/provision.sh",
                 esp_err_to_name(err));
        return err;
    }
    nvs_handle_t nvs;
    err = nvs_open("node", NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "node is not set up: write its settings with tools/provision.sh");
        return err;
    }
    err = read_text(nvs, "name", s->name, sizeof s->name, true);
    if (err == ESP_OK) err = read_text(nvs, "wifi_ssid", s->wifi_ssid, sizeof s->wifi_ssid, true);
    if (err == ESP_OK) err = read_text(nvs, "wifi_password", s->wifi_password, sizeof s->wifi_password, false);
    if (err == ESP_OK) err = read_text(nvs, "wifi_mac", s->wifi_mac, sizeof s->wifi_mac, false);
    if (err == ESP_OK) err = read_text(nvs, "mqtt_uri", s->mqtt_uri, sizeof s->mqtt_uri, true);
    if (err == ESP_OK) err = read_text(nvs, "mqtt_password", s->mqtt_password, sizeof s->mqtt_password, false);
    nvs_close(nvs);
    if (err != ESP_OK) {
        return err;
    }
    if (!name_is_plain(s->name)) {
        ESP_LOGE(TAG, "name may hold only letters, digits, '-' and '_'");
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGI(TAG, "this is %s", s->name);
    return ESP_OK;
}

esp_err_t settings_read(const char *key, char *value, size_t size)
{
    nvs_handle_t nvs;
    value[0] = '\0';
    nvs_flash_init();   /* a role may read before node_connect; a second init changes nothing */
    esp_err_t err = nvs_open("node", NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_get_str(nvs, key, value, &size);
    nvs_close(nvs);
    if (err != ESP_OK) {
        value[0] = '\0';
    }
    return err;
}
