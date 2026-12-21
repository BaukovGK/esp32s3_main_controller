/**
 * @file mock_power_meter.c
 * @brief Мок-реализация power_meter API (один трёхфазный вводной KWS-306L)
 */
#include "mock_power_meter.h"
#include <math.h>
#include <string.h>

static power_meter_data_t s_data;

void mock_pm_reset(void)
{
    memset(&s_data, 0, sizeof(s_data));
}

void mock_pm_set_3phase(float ua, float ub, float uc,
                        float ia, float ib, float ic,
                        float p_total_W, float energy_total_kWh,
                        float freq_Hz, float temp_C, bool online)
{
    memset(&s_data, 0, sizeof(s_data));
    s_data.voltage_V[0]      = ua;
    s_data.voltage_V[1]      = ub;
    s_data.voltage_V[2]      = uc;
    s_data.current_A[0]      = ia;
    s_data.current_A[1]      = ib;
    s_data.current_A[2]      = ic;
    s_data.power_total_W     = p_total_W;
    s_data.energy_total_kWh  = energy_total_kWh;
    s_data.frequency_Hz      = freq_Hz;
    s_data.temperature_C     = temp_C;
    s_data.power_factor      = 0.98f;
    s_data.relay_closed      = true;
    s_data.online            = online;
    s_data.valid             = online;
}

void power_meter_init(void)   { mock_pm_reset(); }
void power_meter_update(void) {}

void power_meter_get_data(power_meter_data_t *out)
{
    if (out) *out = s_data;
}

float power_meter_get_phase_voltage(uint8_t phase)
{
    if (phase >= PM_PHASE_COUNT || !s_data.valid) return NAN;
    return s_data.voltage_V[phase];
}

float power_meter_get_phase_current(uint8_t phase)
{
    if (phase >= PM_PHASE_COUNT || !s_data.valid) return NAN;
    return s_data.current_A[phase];
}

float power_meter_get_total_power(void)
{
    return s_data.valid ? s_data.power_total_W : NAN;
}

float power_meter_get_total_energy(void)
{
    return s_data.valid ? s_data.energy_total_kWh : NAN;
}

float power_meter_get_frequency(void)
{
    return s_data.valid ? s_data.frequency_Hz : NAN;
}

float power_meter_get_temperature(void)
{
    return s_data.valid ? s_data.temperature_C : NAN;
}

bool power_meter_is_online(void)
{
    return s_data.online;
}
