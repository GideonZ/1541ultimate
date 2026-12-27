/*
 * log_test.c
 *
 * The module's console log must not hold a WiFi password. attempt_connect() and
 * wifi_list_aps() are cut out of each module's wifi_modem.c as they are (Makefile) and run
 * with every ESP_LOG line captured. A program of its own: the cases of module_*_test.cpp
 * replace wifi_list_aps() with a stand-in.
 */

#include <stdarg.h>
#include <stdlib.h>
#include "module_env.h"

#define SSID     "HomeNet"
#define PASSWORD "secret-pw"

static char log_text[4096];

static void log_line(const char *format, ...)
{
    size_t used = strlen(log_text);
    va_list args;
    va_start(args, format);
    vsnprintf(log_text + used, sizeof(log_text) - used, format, args);
    va_end(args);
    used = strlen(log_text);
    snprintf(log_text + used, sizeof(log_text) - used, "\n");
}

#undef ESP_LOGI
#undef ESP_LOGW
#undef ESP_LOGE
#define ESP_LOGI(tag, ...) log_line(__VA_ARGS__)
#define ESP_LOGW(tag, ...) log_line(__VA_ARGS__)
#define ESP_LOGE(tag, ...) log_line(__VA_ARGS__)

/* What the two functions use */
uint16_t connected_g;
QueueHandle_t connect_events;
esp_err_t esp_wifi_disconnect(void) { return ESP_OK; }
esp_err_t esp_wifi_connect(void) { return ESP_OK; }
esp_err_t esp_wifi_set_config(wifi_interface_t interface, wifi_config_t *conf) { return ESP_OK; }
BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t ticks) { return pdFALSE; }
BaseType_t xQueueReset(QueueHandle_t queue) { return pdTRUE; }

/* One stored AP, in the first slot */
typedef int nvs_handle_t;
#define NVS_READWRITE 1
static esp_err_t nvs_open(const char *space, int mode, nvs_handle_t *handle) { return ESP_OK; }
static void nvs_close(nvs_handle_t handle) { }
static esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *value, size_t *len)
{
    if (strcmp(key, "sa0") == 0) {
        strcpy(value, SSID);
    } else if (strcmp(key, "pa0") == 0) {
        strcpy(value, PASSWORD);
    } else {
        return ESP_ERR_NOT_FOUND;
    }
    return ESP_OK;
}

#include "log_code.in"

static int failures;

static void check_log(const char *what)
{
    if (!strstr(log_text, SSID)) {
        printf("FAIL %s: the SSID is not logged\n", what);
        failures++;
    }
    if (strstr(log_text, PASSWORD)) {
        printf("FAIL %s: the password is logged\n%s", what, log_text);
        failures++;
    }
    log_text[0] = 0;
}

int main(void)
{
    char ssid[32] = SSID, password[64] = PASSWORD;

    attempt_connect(ssid, password, WIFI_AUTH_WPA2_PSK, NULL, 0);
    check_log("attempt_connect");

    wifi_list_aps();
    check_log("wifi_list_aps");

    if (failures) {
        printf("%d log check(s) failed\n", failures);
        return 1;
    }
    printf("log checks passed\n");
    return 0;
}
