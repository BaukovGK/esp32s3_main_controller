/**
 * @file diagnostics.c
 * @brief Сбор системной диагностики
 */
#include "diagnostics.h"
#include "modbus_poller.h"

#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/portmacro.h"

#include <string.h>

/* Зарегистрированные постоянные задачи (защищены спинлоком от UAF при удалении разовых задач) */
static struct {
    const char   *name;
    TaskHandle_t  handle;
} s_tasks[DIAG_MAX_TASKS];
static int s_task_count = 0;
static char s_ip_str[20] = "";
static portMUX_TYPE s_tasks_mux = portMUX_INITIALIZER_UNLOCKED;

void diagnostics_set_ip(const char *ip)
{
    portENTER_CRITICAL(&s_tasks_mux);
    if (ip && ip[0]) {
        strncpy(s_ip_str, ip, sizeof(s_ip_str) - 1);
        s_ip_str[sizeof(s_ip_str) - 1] = '\0';
    } else {
        s_ip_str[0] = '\0';
    }
    portEXIT_CRITICAL(&s_tasks_mux);
}

void diagnostics_get_ip(char *buf, size_t len)
{
    if (!buf || len == 0) return;
    portENTER_CRITICAL(&s_tasks_mux);
    strncpy(buf, s_ip_str, len - 1);
    buf[len - 1] = '\0';
    portEXIT_CRITICAL(&s_tasks_mux);
}

void diagnostics_register_task(const char *name, TaskHandle_t handle)
{
    if (handle == NULL || name == NULL) return;
    portENTER_CRITICAL(&s_tasks_mux);
    if (s_task_count < DIAG_MAX_TASKS) {
        s_tasks[s_task_count].name = name;
        s_tasks[s_task_count].handle = handle;
        s_task_count++;
    }
    portEXIT_CRITICAL(&s_tasks_mux);
}

void diagnostics_unregister_task(TaskHandle_t handle)
{
    if (handle == NULL) return;
    portENTER_CRITICAL(&s_tasks_mux);
    for (int i = 0; i < s_task_count; i++) {
        if (s_tasks[i].handle == handle) {
            for (int j = i; j < s_task_count - 1; j++) {
                s_tasks[j] = s_tasks[j + 1];
            }
            s_task_count--;
            break;
        }
    }
    portEXIT_CRITICAL(&s_tasks_mux);
}

void diagnostics_collect(diagnostics_data_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));

    /* Система */
    out->free_heap = esp_get_free_heap_size();
    out->min_free_heap = esp_get_minimum_free_heap_size();
    out->uptime_us = esp_timer_get_time();

    /* Снимок зарегистрированных задач перед чтением TCB */
    struct {
        const char   *name;
        TaskHandle_t  handle;
    } snap[DIAG_MAX_TASKS];
    int cnt = 0;

    portENTER_CRITICAL(&s_tasks_mux);
    cnt = s_task_count;
    for (int i = 0; i < cnt; i++) {
        snap[i].name   = s_tasks[i].name;
        snap[i].handle = s_tasks[i].handle;
    }
    portEXIT_CRITICAL(&s_tasks_mux);

    out->task_count = cnt;
    for (int i = 0; i < cnt; i++) {
        out->tasks[i].name = snap[i].name;
        out->tasks[i].stack_free =
            uxTaskGetStackHighWaterMark(snap[i].handle) * sizeof(StackType_t);
    }

    /* Modbus — динамический список всех 5 устройств из poller'а */
    out->mb_count = modbus_poller_get_slave_addrs(out->mb_addrs, DIAG_MAX_MB_DEVICES);
    for (size_t i = 0; i < out->mb_count; i++) {
        out->mb_errors[i] = modbus_poller_get_error_count(out->mb_addrs[i]);
        out->mb_online[i] = modbus_poller_is_device_online(out->mb_addrs[i]);
    }
}
