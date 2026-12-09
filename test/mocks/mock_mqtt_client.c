#include "mock_mqtt_client.h"
#include <stdio.h>
#include <string.h>

mock_mqtt_message_t mock_mqtt_published[MOCK_MQTT_MAX_MESSAGES];
int mock_mqtt_publish_count;
mock_mqtt_message_t mock_mqtt_subscriptions[MOCK_MQTT_MAX_MESSAGES];
int mock_mqtt_subscribe_count;

static void copy_message(mock_mqtt_message_t *dst, const char *topic,
                         const char *data, int len, int qos, int retain)
{
    size_t data_len = len > 0 ? (size_t)len : (data ? strlen(data) : 0);
    snprintf(dst->topic, sizeof(dst->topic), "%s", topic ? topic : "");
    if (data_len >= sizeof(dst->payload)) data_len = sizeof(dst->payload) - 1;
    if (data && data_len) memcpy(dst->payload, data, data_len);
    dst->payload[data_len] = '\0';
    dst->qos = qos;
    dst->retain = retain;
}

void mock_mqtt_client_reset(void)
{
    memset(mock_mqtt_published, 0, sizeof(mock_mqtt_published));
    memset(mock_mqtt_subscriptions, 0, sizeof(mock_mqtt_subscriptions));
    mock_mqtt_publish_count = 0;
    mock_mqtt_subscribe_count = 0;
}

int esp_mqtt_client_publish(esp_mqtt_client_handle_t client,
                            const char *topic, const char *data, int len,
                            int qos, int retain)
{
    (void)client;
    if (mock_mqtt_publish_count < MOCK_MQTT_MAX_MESSAGES) {
        copy_message(&mock_mqtt_published[mock_mqtt_publish_count],
                     topic, data, len, qos, retain);
    }
    return ++mock_mqtt_publish_count;
}

int esp_mqtt_client_subscribe(esp_mqtt_client_handle_t client,
                              const char *topic, int qos)
{
    (void)client;
    if (mock_mqtt_subscribe_count < MOCK_MQTT_MAX_MESSAGES) {
        copy_message(&mock_mqtt_subscriptions[mock_mqtt_subscribe_count],
                     topic, "", 0, qos, 0);
    }
    return ++mock_mqtt_subscribe_count;
}
