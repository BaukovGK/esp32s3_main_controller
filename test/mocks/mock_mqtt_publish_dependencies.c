#include "state_machine.h"
#include "interlocks.h"
#include "doser.h"
#include "telemetry.h"
#include "alarm_manager.h"
#include "diagnostics.h"
#include "ota_manager.h"
#include <string.h>

sm_status_t state_machine_get_status(void)
{
    sm_status_t status = {
        .state = SM_IDLE,
        .auto_sub = AUTO_STARTING_PUMP1,
        .wash_sub = WASH_WAIT_HEAT,
        .fault_flags = 0,
    };
    return status;
}

const char *sm_state_name(sm_state_t st)
{
    static const char *names[] = {"IDLE", "AUTO", "WASHING", "MANUAL", "FAULT"};
    return (st >= 0 && st < 5) ? names[st] : "UNKNOWN";
}

const char *sm_auto_sub_name(auto_substate_t sub)
{
    static const char *names[] = {
        "STARTING_PUMP1", "RAMP", "STARTING_PUMP2", "FILLING_INTERM",
        "STARTING_PUMP3", "RUNNING", "STOPPING",
    };
    return (sub >= 0 && sub < 7) ? names[sub] : "UNKNOWN";
}

const char *sm_wash_sub_name(wash_substate_t sub)
{
    static const char *names[] = {
        "WAIT_HEAT", "HEATING", "WAIT_SUPPLY", "SUPPLY",
        "WAIT_DRAIN", "DRAIN", "DONE",
    };
    return (sub >= 0 && sub < 7) ? names[sub] : "UNKNOWN";
}

void interlocks_check(bool manual_mode, interlock_result_t *result)
{
    (void)manual_mode;
    memset(result, 0, sizeof(*result));
}

doser_state_t doser_get_state(void)
{
    return DOSER_OFF;
}

bool doser_is_enabled(void)
{
    return false;
}

const telemetry_data_t *telemetry_get(void)
{
    static const telemetry_data_t data = {0};
    return &data;
}

const char *alarm_category_str(alarm_category_t cat)
{
    (void)cat;
    return "INFO";
}

const char *alarm_code_str(alarm_code_t code)
{
    (void)code;
    return "TEST_ALARM";
}

void diagnostics_collect(diagnostics_data_t *out)
{
    memset(out, 0, sizeof(*out));
}

static char s_mock_ip[24] = "192.168.88.20";

void diagnostics_set_ip(const char *ip)
{
    if (!ip) {
        s_mock_ip[0] = '\0';
        return;
    }
    strncpy(s_mock_ip, ip, sizeof(s_mock_ip) - 1);
    s_mock_ip[sizeof(s_mock_ip) - 1] = '\0';
}

void diagnostics_get_ip(char *buf, size_t len)
{
    if (!buf || len == 0) return;
    strncpy(buf, s_mock_ip, len - 1);
    buf[len - 1] = '\0';
}

void ota_manager_get_status(ota_status_t *out)
{
    memset(out, 0, sizeof(*out));
    strncpy(out->running_version, "1.0.0", sizeof(out->running_version) - 1);
    strncpy(out->running_partition, "ota_0", sizeof(out->running_partition) - 1);
    strncpy(out->next_partition, "ota_1", sizeof(out->next_partition) - 1);
    out->allowed = true;
}

const char *ota_state_str(ota_state_t st)
{
    (void)st;
    return "idle";
}
