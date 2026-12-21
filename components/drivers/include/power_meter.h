/**
 * @file power_meter.h
 * @brief Драйвер вводного трёхфазного счётчика электроэнергии KWS-306L (RS-485 Modbus RTU)
 *
 * В шкафу автоматизации установлен ОДИН трёхфазный счётчик KWS-306L (Slave 20,
 * MB_ADDR_KWS_MAINS), измеряющий входные показатели питающей сети по всем трём
 * фазам (L1/A, L2/B, L3/C) и общее энергопотребление установки обратного осмоса.
 *
 * Опрашивается одним блоком FC 0x03 с регистра 0x000E длиной 50 регистров (0x000E..0x003F).
 * Порядок слов 32-битных регистров KWS-306L — Big-Endian (High Word First):
 *   uint32_val = ((uint32_t)reg[0] << 16) | reg[1].
 */
#pragma once

#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PM_PHASE_COUNT  3   /* Фазы L1 (A=0), L2 (B=1), L3 (C=2) */

typedef struct {
    float    voltage_V[PM_PHASE_COUNT];         /* Фазные напряжения Ua, Ub, Uc, В (0x000E..0x0010 ÷ 100) */
    float    current_A[PM_PHASE_COUNT];         /* Фазные токи Ia, Ib, Ic, А (0x0011..0x0016 uint32 ÷ 1000) */
    float    power_W[PM_PHASE_COUNT];           /* Активная мощность фаз Pa, Pb, Pc, Вт (0x0019..0x001E uint32 ÷ 10) */
    float    energy_phase_kWh[PM_PHASE_COUNT];  /* Накопленная энергия фаз Ea, Eb, Ec, кВт·ч (0x0036..0x003B uint32 ÷ 100) */
    float    power_total_W;                     /* Суммарная активная мощность установки, Вт (0x0017 uint32 ÷ 10) */
    float    energy_total_kWh;                  /* Суммарная накопленная энергия установки, кВт·ч (0x0034 uint32 ÷ 100) */
    float    power_factor;                      /* Суммарный cos φ (0x002F ÷ 1000) */
    float    frequency_Hz;                      /* Частота сети, Гц (0x0033 ÷ 100) */
    float    temperature_C;                     /* Температура корпуса/клеммника счётчика, °C (0x003C int16) */
    uint16_t alarm_flags;                       /* Битовая маска встроенных защит KWS-306L (0x003E) */
    bool     relay_closed;                      /* Состояние встроенного силового реле (0x003F != 0) */
    bool     online;                            /* Счётчик отвечает на шине RS-485 */
    bool     valid;                             /* online && first_poll_done */
} power_meter_data_t;

void  power_meter_init(void);
void  power_meter_update(void);
void  power_meter_get_data(power_meter_data_t *out);

float power_meter_get_phase_voltage(uint8_t phase);
float power_meter_get_phase_current(uint8_t phase);
float power_meter_get_total_power(void);
float power_meter_get_total_energy(void);
float power_meter_get_frequency(void);
float power_meter_get_temperature(void);
bool  power_meter_is_online(void);

#ifdef __cplusplus
}
#endif
