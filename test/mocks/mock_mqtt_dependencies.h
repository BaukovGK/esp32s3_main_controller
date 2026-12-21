#pragma once

#include "state_machine.h"
#include <stdbool.h>
#include <stdint.h>

extern int mock_mqtt_last_command;
extern int mock_mqtt_sync_count;
extern int mock_mqtt_config_publish_count;
extern int mock_mqtt_silence_count;
extern int mock_mqtt_doser_enabled;
extern uint8_t mock_mqtt_last_do_mask;
extern sm_state_t mock_mqtt_sm_state;
extern int mock_mqtt_ota_publish_count;
extern int mock_mqtt_ota_rollback_count;
extern char mock_mqtt_last_ota_url[128];

void mock_mqtt_dependencies_reset(void);
void mqtt_app_request_sync(void);
void mqtt_app_request_config_publish(void);
void mqtt_app_request_ota_publish(void);
