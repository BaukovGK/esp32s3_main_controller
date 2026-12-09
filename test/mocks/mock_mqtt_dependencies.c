#include "mock_mqtt_dependencies.h"
#include "doser.h"
#include "hal_buzzer.h"

int mock_mqtt_last_command;
int mock_mqtt_sync_count;
int mock_mqtt_config_publish_count;
int mock_mqtt_silence_count;
int mock_mqtt_doser_enabled;
uint8_t mock_mqtt_last_do_mask;
sm_state_t mock_mqtt_sm_state;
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
