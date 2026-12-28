#include "unity.h"
#include "mock_config_manager.h"
#include "mock_mqtt_client.h"
#include "mock_mqtt_dependencies.h"
#include "state_machine.h"
#include <string.h>

void mqtt_subscribe_all(esp_mqtt_client_handle_t client);
void mqtt_subscribe_handle_message(const char *topic, int topic_len,
                                   const char *data, int data_len);

void setUp(void)
{
    mock_config_set_defaults();
    mock_mqtt_client_reset();
    mock_mqtt_dependencies_reset();
}

void tearDown(void) {}

static void send_message(const char *topic, const char *payload)
{
    mqtt_subscribe_handle_message(topic, (int)strlen(topic),
                                  payload, (int)strlen(payload));
}

static void test_mode_accepts_only_exact_commands(void)
{
    static const struct {
        const char *payload;
        sm_command_t command;
    } valid[] = {
        {"start_auto", CMD_START_AUTO},
        {"stop", CMD_STOP},
        {"start_washing", CMD_START_WASHING},
        {"confirm_wash", CMD_CONFIRM_WASH_PHASE},
        {"set_manual", CMD_SET_MANUAL},
        {"reset_fault", CMD_RESET_FAULT},
    };
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
        mock_mqtt_last_command = CMD_NONE;
        send_message("ro_plant/command/mode", valid[i].payload);
        TEST_ASSERT_EQUAL_INT(valid[i].command, mock_mqtt_last_command);
    }
}

static void test_mode_rejects_empty_prefix_and_extended_payloads(void)
{
    static const char *invalid[] = {
        "", "start", "start_aut", "start_auto_extra",
        "stop_now", "AUTO", "start_washing_extra", "reset",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        mock_mqtt_last_command = CMD_NONE;
        send_message("ro_plant/command/mode", invalid[i]);
        TEST_ASSERT_EQUAL_INT(CMD_NONE, mock_mqtt_last_command);
    }
}

static void test_sync_requires_empty_payload(void)
{
    send_message("ro_plant/command/sync", "");
    TEST_ASSERT_EQUAL_INT(1, mock_mqtt_sync_count);

    send_message("ro_plant/command/sync", "1");
    TEST_ASSERT_EQUAL_INT(1, mock_mqtt_sync_count);
}

static void test_silence_calls_buzzer_silence(void)
{
    send_message("ro_plant/command/silence", "");
    TEST_ASSERT_EQUAL_INT(1, mock_mqtt_silence_count);
}

static void test_timeouts_preserve_existing_and_update_step_timeout(void)
{
    send_message("ro_plant/settings/timeouts", "{\"step_timeout_s\":120}");

    const plant_config_t *cfg = config_manager_get();
    TEST_ASSERT_EQUAL_INT32(3000, cfg->timeouts.pump_confirm_ms);
    TEST_ASSERT_EQUAL_INT32(15000, cfg->timeouts.pump_ramp_ms);
    TEST_ASSERT_EQUAL_INT32(120, cfg->timeouts.step_timeout_s);
    TEST_ASSERT_EQUAL_INT(1, mock_mqtt_config_publish_count);
}

static void test_subscriptions_include_sync(void)
{
    mqtt_subscribe_all(NULL);
    TEST_ASSERT_EQUAL_INT(8, mock_mqtt_subscribe_count);
    bool found_sync = false;
    bool found_ota = false;
    for (int i = 0; i < mock_mqtt_subscribe_count; i++) {
        if (strcmp(mock_mqtt_subscriptions[i].topic, "ro_plant/command/sync") == 0) {
            found_sync = true;
            TEST_ASSERT_EQUAL_INT(1, mock_mqtt_subscriptions[i].qos);
        }
        if (strcmp(mock_mqtt_subscriptions[i].topic, "ro_plant/command/ota") == 0) {
            found_ota = true;
            TEST_ASSERT_EQUAL_INT(1, mock_mqtt_subscriptions[i].qos);
        }
    }
    TEST_ASSERT_TRUE(found_sync);
    TEST_ASSERT_TRUE(found_ota);
}

static void test_ota_command_triggers_pull_and_rollback(void)
{
    send_message("ro_plant/command/ota", "{\"url\":\"http://192.168.1.10:8088/basic.bin\"}");
    TEST_ASSERT_EQUAL_STRING("http://192.168.1.10:8088/basic.bin", mock_mqtt_last_ota_url);
    TEST_ASSERT_EQUAL_INT(1, mock_mqtt_ota_publish_count);

    send_message("ro_plant/command/ota", "{\"action\":\"rollback\"}");
    TEST_ASSERT_EQUAL_INT(1, mock_mqtt_ota_rollback_count);
    TEST_ASSERT_EQUAL_INT(2, mock_mqtt_ota_publish_count);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_mode_accepts_only_exact_commands);
    RUN_TEST(test_mode_rejects_empty_prefix_and_extended_payloads);
    RUN_TEST(test_sync_requires_empty_payload);
    RUN_TEST(test_silence_calls_buzzer_silence);
    RUN_TEST(test_timeouts_preserve_existing_and_update_step_timeout);
    RUN_TEST(test_subscriptions_include_sync);
    RUN_TEST(test_ota_command_triggers_pull_and_rollback);
    return UNITY_END();
}
