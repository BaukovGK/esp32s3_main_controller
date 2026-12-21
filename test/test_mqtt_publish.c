#include "unity.h"
#include "mock_config_manager.h"
#include "mock_mqtt_client.h"
#include "cJSON.h"
#include <string.h>

void mqtt_publish_config_snapshot(esp_mqtt_client_handle_t client, const char *section);

void setUp(void)
{
    mock_config_set_defaults();
    mock_mqtt_client_reset();
}

void tearDown(void) {}

static cJSON *payload_at(int index)
{
    return cJSON_Parse(mock_mqtt_published[index].payload);
}

static void assert_message_metadata(int index, const char *topic)
{
    TEST_ASSERT_EQUAL_STRING(topic, mock_mqtt_published[index].topic);
    TEST_ASSERT_EQUAL_INT(1, mock_mqtt_published[index].qos);
    TEST_ASSERT_EQUAL_INT(1, mock_mqtt_published[index].retain);
}

static void test_config_snapshot_publishes_all_sections_retained(void)
{
    mqtt_publish_config_snapshot(NULL, NULL);

    TEST_ASSERT_EQUAL_INT(5, mock_mqtt_publish_count);
    assert_message_metadata(0, "ro_plant/status/config/pressure");
    assert_message_metadata(1, "ro_plant/status/config/doser");
    assert_message_metadata(2, "ro_plant/status/config/washing");
    assert_message_metadata(3, "ro_plant/status/config/timeouts");
    assert_message_metadata(4, "ro_plant/status/config/kws");

    cJSON *pressure = payload_at(0);
    TEST_ASSERT_NOT_NULL(pressure);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 5.5f, cJSON_GetObjectItem(pressure, "p1_max")->valuedouble);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 35.0f, cJSON_GetObjectItem(pressure, "p3_max")->valuedouble);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 8.0f, cJSON_GetObjectItem(pressure, "p4_max")->valuedouble);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 1.0f, cJSON_GetObjectItem(pressure, "filter_dp_warn")->valuedouble);
    cJSON_Delete(pressure);

    cJSON *doser = payload_at(1);
    TEST_ASSERT_NOT_NULL(doser);
    TEST_ASSERT_EQUAL_INT(5, cJSON_GetObjectItem(doser, "run_time_min")->valueint);
    TEST_ASSERT_EQUAL_INT(60, cJSON_GetObjectItem(doser, "cycle_time_min")->valueint);
    cJSON_Delete(doser);

    cJSON *washing = payload_at(2);
    TEST_ASSERT_NOT_NULL(washing);
    TEST_ASSERT_EQUAL_INT(30, cJSON_GetObjectItem(washing, "heat_timeout_min")->valueint);
    TEST_ASSERT_EQUAL_INT(20, cJSON_GetObjectItem(washing, "supply_time_min")->valueint);
    TEST_ASSERT_EQUAL_INT(5, cJSON_GetObjectItem(washing, "drain_time_min")->valueint);
    TEST_ASSERT_EQUAL_INT(60, cJSON_GetObjectItem(washing, "doser_time_s")->valueint);
    cJSON_Delete(washing);
}

static void test_config_snapshot_timeout_contains_step_and_current_values(void)
{
    mock_config_get_mutable()->timeouts.step_timeout_s = 90;
    mqtt_publish_config_snapshot(NULL, "timeouts");

    TEST_ASSERT_EQUAL_INT(1, mock_mqtt_publish_count);
    assert_message_metadata(0, "ro_plant/status/config/timeouts");
    cJSON *json = payload_at(0);
    TEST_ASSERT_NOT_NULL(json);
    TEST_ASSERT_EQUAL_INT(3000, cJSON_GetObjectItem(json, "pump_confirm_ms")->valueint);
    TEST_ASSERT_EQUAL_INT(15000, cJSON_GetObjectItem(json, "pump_ramp_ms")->valueint);
    TEST_ASSERT_EQUAL_INT(90, cJSON_GetObjectItem(json, "step_timeout_s")->valueint);
    cJSON_Delete(json);
}

static void test_config_snapshot_rejects_unknown_section(void)
{
    mqtt_publish_config_snapshot(NULL, "mqtt");
    TEST_ASSERT_EQUAL_INT(0, mock_mqtt_publish_count);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_config_snapshot_publishes_all_sections_retained);
    RUN_TEST(test_config_snapshot_timeout_contains_step_and_current_values);
    RUN_TEST(test_config_snapshot_rejects_unknown_section);
    return UNITY_END();
}
