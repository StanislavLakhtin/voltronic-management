#include "firmware.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mqtt_link.h"

static const char *TAG = "firmware";

/* Time to join Wi-Fi and the broker and then hold the link LINK_HELD_US (3 minutes). */
#define FIRMWARE_TRIAL_MINUTES 15
#define URL_MAX 256

static char latest_url[URL_MAX];   /* MQTT task only */
static char install_topic[128];
static char url_topic[96];
static volatile bool installing;   /* set by the MQTT task, cleared by the update task when it fails */
static esp_timer_handle_t trial;

/* The state Home Assistant's update entity reads. */
static void report(bool in_progress, int percent)
{
    char text[160];
    if (in_progress) {
        snprintf(text, sizeof text, "{\"installed_version\":\"%s\",\"in_progress\":true,\"update_percentage\":%d}",
                 esp_app_get_description()->version, percent);
    } else {
        snprintf(text, sizeof text, "{\"installed_version\":\"%s\",\"in_progress\":false,\"update_percentage\":null}",
                 esp_app_get_description()->version);
    }
    mqtt_link_publish_essential("firmware", text);
}

static void trial_failed(void *arg)
{
    ESP_LOGE(TAG, "no link held within %d minutes on new firmware, going back", FIRMWARE_TRIAL_MINUTES);
    esp_ota_mark_app_invalid_rollback_and_reboot();
}

static bool on_trial(void)
{
    esp_ota_img_states_t state;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

void firmware_start(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    ESP_LOGI(TAG, "%s %s", app->project_name, app->version);
    if (!on_trial()) {
        return;
    }
    ESP_LOGW(TAG, "first run after an update: it stays if a link to the broker holds within %d minutes",
             FIRMWARE_TRIAL_MINUTES);
    const esp_timer_create_args_t args = {.callback = trial_failed, .name = "firmware trial"};
    if (esp_timer_create(&args, &trial) == ESP_OK) {
        esp_timer_start_once(trial, (uint64_t)FIRMWARE_TRIAL_MINUTES * 60 * 1000000);
    }
}

/*
 * A broker that answers proves little: on 12 December one answered every time
 * and dropped the node a second later, for bytes the firmware itself sent.
 * Only a link that holds shows the firmware does its job.
 */
void firmware_link_held(void)
{
    if (on_trial()) {
        esp_timer_stop(trial);
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "the link held, the update stays");
    }
}

void firmware_on_connect(const char *role)
{
    snprintf(url_topic, sizeof url_topic, "%s/firmware/%s/url", CONFIG_NODE_MQTT_TOPIC_PREFIX, role);
    snprintf(install_topic, sizeof install_topic, "%s/firmware/install", mqtt_link_base());
    mqtt_link_subscribe(url_topic);
    mqtt_link_subscribe(install_topic);
    report(installing, 0);
}

/* Downloads, checks and installs; never returns on success. */
static void install(void *arg)
{
    char *url = arg;
    ESP_LOGI(TAG, "downloading %s", url);
    report(true, 0);

    const esp_http_client_config_t http = {.url = url, .timeout_ms = 15000, .keep_alive_enable = true};
    const esp_https_ota_config_t config = {.http_config = &http};
    esp_https_ota_handle_t ota = NULL;
    esp_err_t err = esp_https_ota_begin(&config, &ota);
    esp_app_desc_t image;
    if (err == ESP_OK) {
        err = esp_https_ota_get_img_desc(ota, &image);
    }
    if (err == ESP_OK && strcmp(image.project_name, esp_app_get_description()->project_name) != 0) {
        ESP_LOGE(TAG, "the file is firmware of \"%s\", not of this node", image.project_name);
        err = ESP_ERR_INVALID_VERSION;
    }
    int reported = 0;
    while (err == ESP_OK && (err = esp_https_ota_perform(ota)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        int size = esp_https_ota_get_image_size(ota);
        int percent = size > 0 ? (int)((int64_t)esp_https_ota_get_image_len_read(ota) * 100 / size) : 0;
        if (percent >= reported + 10) {
            reported = percent - percent % 10;
            report(true, reported);
        }
        err = ESP_OK;
    }
    if (err == ESP_OK && !esp_https_ota_is_complete_data_received(ota)) {
        err = ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_OK) {
        err = esp_https_ota_finish(ota);   /* checks the signature before it switches */
        ota = NULL;
    }
    if (ota != NULL) {
        esp_https_ota_abort(ota);
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "installed %s, restarting", image.version);
        report(true, 100);
        vTaskDelay(pdMS_TO_TICKS(2000));   /* let the console and the state leave */
        esp_restart();
    }
    ESP_LOGE(TAG, "update failed: %s; the current firmware stays", esp_err_to_name(err));
    free(url);
    installing = false;
    report(false, 0);
    vTaskDelete(NULL);
}

bool firmware_on_message(const char *topic, const char *payload)
{
    if (strcmp(topic, url_topic) == 0) {
        strlcpy(latest_url, payload, sizeof latest_url);
        return true;
    }
    if (strcmp(topic, install_topic) != 0) {
        return false;
    }
    if (strcmp(payload, "install") != 0) {
        return true;
    }
    if (installing) {
        ESP_LOGW(TAG, "an update is already running");
    } else if (latest_url[0] == '\0') {
        ESP_LOGW(TAG, "the server has not published %s yet", url_topic);
    } else {
        char *url = strdup(latest_url);
        installing = true;
        if (url == NULL || xTaskCreate(install, "firmware update", 8192, url, 3, NULL) != pdPASS) {
            free(url);
            installing = false;
            ESP_LOGE(TAG, "no memory to start the update");
        }
    }
    return true;
}
