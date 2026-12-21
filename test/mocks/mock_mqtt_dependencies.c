#include "mock_mqtt_dependencies.h"
#include "doser.h"
#include "hal_buzzer.h"
#include "ota_manager.h"
#include <string.h>

int mock_mqtt_last_command;
int mock_mqtt_sync_count;
int mock_mqtt_config_publish_count;
int mock_mqtt_silence_count;
int mock_mqtt_doser_enabled;
uint8_t mock_mqtt_last_do_mask;
sm_state_t mock_mqtt_sm_state;
int mock_mqtt_ota_publish_count;
int mock_mqtt_ota_rollback_count;
char mock_mqtt_last_ota_url[128];
static uint8_t s_manual_do_mask;

void mock_mqtt_dependencies_reset(void)
{
    mock_mqtt_last_command = CMD_NONE;
    mock_mqtt_sync_count = 0;
    mock_mqtt_config_publish_count = 0;
    mock_mqtt_silence_count = 0;
    mock_mqtt_doser_enabled = -1;
    mock_mqtt_last_do_mask = 0;
    mock_mqtt_sm_state = SM_IDLE;
    mock_mqtt_ota_publish_count = 0;
    mock_mqtt_ota_rollback_count = 0;
    mock_mqtt_last_ota_url[0] = '\0';
    s_manual_do_mask = 0;
}

void state_machine_send_command(sm_command_t cmd)
{
    mock_mqtt_last_command = cmd;
}

sm_state_t state_machine_get_state(void)
{
    return mock_mqtt_sm_state;
}

void state_machine_manual_set_do(uint8_t mask)
{
    mock_mqtt_last_do_mask = mask;
    s_manual_do_mask = mask;
}

uint8_t state_machine_get_manual_do_mask(void)
{
    return s_manual_do_mask;
}

void doser_enable(bool enabled)
{
    mock_mqtt_doser_enabled = enabled;
}

void hal_buzzer_silence(void)
{
    mock_mqtt_silence_count++;
}

void mqtt_app_request_sync(void)
{
    mock_mqtt_sync_count++;
}

void mqtt_app_request_config_publish(void)
{
    mock_mqtt_config_publish_count++;
}

void mqtt_app_request_ota_publish(void)
{
    mock_mqtt_ota_publish_count++;
}

esp_err_t ota_manager_start_pull(const char *url, char *err_buf, size_t err_len)
{
    (void)err_buf; (void)err_len;
    if (!url) return ESP_ERR_INVALID_ARG;
    strncpy(mock_mqtt_last_ota_url, url, sizeof(mock_mqtt_last_ota_url) - 1);
    mock_mqtt_last_ota_url[sizeof(mock_mqtt_last_ota_url) - 1] = '\0';
    return ESP_OK;
}

esp_err_t ota_manager_rollback(char *err_buf, size_t err_len)
{
    (void)err_buf; (void)err_len;
    mock_mqtt_ota_rollback_count++;
    return ESP_OK;
}

esp_err_t ota_manager_confirm_boot(void)
{
    return ESP_OK;
}
