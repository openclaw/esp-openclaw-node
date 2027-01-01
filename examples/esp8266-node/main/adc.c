// SPDX-License-Identifier: Apache-2.0
// ESP8266 port of the ESP32 example's ADC1 oneshot wire contract.
#include "driver/adc.h"
#include "esp_openclaw_node_example_adc_node_cmd.h"
#include "esp_openclaw_node_example_json.h"

static esp_err_t read_adc(esp_openclaw_node_handle_t node, void *context,
    const char *json, size_t length, char **out, esp_openclaw_node_error_t *error)
{
    (void)node;
    (void)context;
    (void)length;
    cJSON *params = NULL;
    esp_err_t err = esp_openclaw_node_example_parse_json_params(json, &params, error);
    if (err != ESP_OK) return err;
    cJSON *channel = cJSON_GetObjectItemCaseSensitive(params, "channel");
    bool valid = cJSON_IsNumber(channel) && channel->valuedouble == 0;
    cJSON_Delete(params);
    if (!valid) {
        error->message = "ESP8266 supports only channel 0 (A0)";
        return ESP_ERR_INVALID_ARG;
    }
    uint16_t raw = 0;
    err = adc_read(&raw);
    // The SDK can return ESP_OK with the TOUT failure sentinel 0xffff.
    if (err != ESP_OK || raw > 1023) {
        error->message = "ADC read failed";
        return err == ESP_OK ? ESP_FAIL : err;
    }
    cJSON *obj = cJSON_CreateObject();
    if (!obj || !cJSON_AddNumberToObject(obj, "unit", 1) ||
        !cJSON_AddNumberToObject(obj, "channel", 0) ||
        !cJSON_AddNumberToObject(obj, "raw", raw)) {
        cJSON_Delete(obj);
        return ESP_ERR_NO_MEM;
    }
    return esp_openclaw_node_example_take_json_payload(obj, out);
}

esp_err_t esp_openclaw_node_example_register_adc_node_commands(esp_openclaw_node_handle_t node)
{
    adc_config_t adc = { .mode = ADC_READ_TOUT_MODE, .clk_div = 16 };
    esp_err_t err = adc_init(&adc);
    if (err != ESP_OK) return err;
    static const esp_openclaw_node_command_t command = {
        .name = "adc.read", .handler = read_adc,
    };
    err = esp_openclaw_node_register_capability(node, "adc");
    return err == ESP_OK ? esp_openclaw_node_register_command(node, &command) : err;
}
