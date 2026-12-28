/**
 * @file mock_power_meter.h
 * @brief Мок драйвера вводного трёхфазного счётчика KWS-306L (Slave 20)
 */
#pragma once

#include "power_meter.h"

void mock_pm_reset(void);

void mock_pm_set_3phase(float ua, float ub, float uc,
                        float ia, float ib, float ic,
                        float p_total_W, float energy_total_kWh,
                        float freq_Hz, float temp_C, bool online);
