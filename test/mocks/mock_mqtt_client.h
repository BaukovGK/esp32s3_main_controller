#pragma once

#include "mqtt_client.h"
#include <stddef.h>

#define MOCK_MQTT_MAX_MESSAGES 32
#define MOCK_MQTT_TOPIC_SIZE 128
#define MOCK_MQTT_PAYLOAD_SIZE 1024

typedef struct {
    char topic[MOCK_MQTT_TOPIC_SIZE];
    char payload[MOCK_MQTT_PAYLOAD_SIZE];
    int qos;
    int retain;
} mock_mqtt_message_t;

extern mock_mqtt_message_t mock_mqtt_published[MOCK_MQTT_MAX_MESSAGES];
extern int mock_mqtt_publish_count;
extern mock_mqtt_message_t mock_mqtt_subscriptions[MOCK_MQTT_MAX_MESSAGES];
extern int mock_mqtt_subscribe_count;

void mock_mqtt_client_reset(void);
