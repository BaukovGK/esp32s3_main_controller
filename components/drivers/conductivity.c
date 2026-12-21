/**
 * @file conductivity.c
 * @brief Драйвер кондуктометров СЛ21-201-100Т (2 канала) и СЛ21-101-100Т (1 канал)
 *
 * Все 3 датчика модификации -100Т:
 *   Электропроводность: uint32(HI, LO) / 100.0f → µS/cm
 *   Температура: int16 / 10.0f → °C
 *
 * Порядок слов по РЭ СЛ21 п. 5.16.3 (стр. 17):
 *   40001 (PDU 0x0000) = X1_LO (младшее слово)
 *   40002 (PDU 0x0001) = X1_HI (старшее слово)
 *   40003 (PDU 0x0002) = t1    (температура × 0.1 °C)
 *   40004 (PDU 0x0003) = X2_LO (только у 2-канального СЛ21-201)
 *   40005 (PDU 0x0004) = X2_HI
 *   40006 (PDU 0x0005) = t2
 */
#include "conductivity.h"
#include "modbus_poller.h"
#include "board_config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include <string.h>
#include <math.h>

static const char *TAG = "cond_drv";

/* Коэффициенты преобразования СЛ21 исполнение -100Т */
#define SL21_COND_DIVISOR   100.0f   /* raw → µS/cm */
#define SL21_TEMP_DIVISOR   10.0f    /* raw → °C */

/* Смещения регистров в блоке канала (3 рег. на канал, 0-based от 0x0000) */
#define SL21_REG_COND_LO    0
#define SL21_REG_COND_HI    1
#define SL21_REG_TEMP       2
#define SL21_CH_STRIDE      3   /* регистров на канал */

static conductivity_data_t s_data;
static portMUX_TYPE s_data_mux = portMUX_INITIALIZER_UNLOCKED;

static uint32_t regs_to_uint32_lo_hi(uint16_t lo, uint16_t hi)
{
    return ((uint32_t)hi << 16) | (uint32_t)lo;
}

void conductivity_init(void)
{
    portENTER_CRITICAL(&s_data_mux);
    memset(&s_data, 0, sizeof(s_data));
    portEXIT_CRITICAL(&s_data_mux);
    ESP_LOGI(TAG, "Драйвер кондуктометров СЛ21 инициализирован (3 канала -100Т)");
}

void conductivity_update(void)
{
    uint16_t c10[CID_COND10_REG_COUNT];
    uint16_t c11[CID_COND11_REG_COUNT];

    esp_err_t err10 = modbus_poller_get_cond10_raw(c10, CID_COND10_REG_COUNT);
    esp_err_t err11 = modbus_poller_get_cond11_raw(c11, CID_COND11_REG_COUNT);

    bool dev10_on = modbus_poller_is_device_online(MB_ADDR_SL21_201) && err10 == ESP_OK;
    bool dev11_on = modbus_poller_is_device_online(MB_ADDR_SL21_101) && err11 == ESP_OK;

    conductivity_data_t snapshot;
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.device10_online = dev10_on;
    snapshot.device11_online = dev11_on;

    /* Slave 10 (СЛ21-201-100Т), канал 1: σ1 (исходная вода) */
    uint32_t raw1 = regs_to_uint32_lo_hi(c10[SL21_REG_COND_LO], c10[SL21_REG_COND_HI]);
    snapshot.conductivity_uS[COND_CH_FEED] = (float)raw1 / SL21_COND_DIVISOR;
    snapshot.temperature_C[COND_CH_FEED]   = (int16_t)c10[SL21_REG_TEMP] / SL21_TEMP_DIVISOR;
    snapshot.channel_ok[COND_CH_FEED]      = dev10_on;

    /* Slave 10 (СЛ21-201-100Т), канал 2: σ2 (пермеат 1-й ступени) */
    uint32_t raw2 = regs_to_uint32_lo_hi(c10[SL21_CH_STRIDE + SL21_REG_COND_LO],
                                         c10[SL21_CH_STRIDE + SL21_REG_COND_HI]);
    snapshot.conductivity_uS[COND_CH_PERM1] = (float)raw2 / SL21_COND_DIVISOR;
    snapshot.temperature_C[COND_CH_PERM1]   = (int16_t)c10[SL21_CH_STRIDE + SL21_REG_TEMP] / SL21_TEMP_DIVISOR;
    snapshot.channel_ok[COND_CH_PERM1]      = dev10_on;

    /* Slave 11 (СЛ21-101-100Т), канал 1: σ3 (товарный пермеат 2-й ступени) */
    uint32_t raw3 = regs_to_uint32_lo_hi(c11[SL21_REG_COND_LO], c11[SL21_REG_COND_HI]);
    snapshot.conductivity_uS[COND_CH_PERM2] = (float)raw3 / SL21_COND_DIVISOR;
    snapshot.temperature_C[COND_CH_PERM2]   = (int16_t)c11[SL21_REG_TEMP] / SL21_TEMP_DIVISOR;
    snapshot.channel_ok[COND_CH_PERM2]      = dev11_on;

    portENTER_CRITICAL(&s_data_mux);
    s_data = snapshot;
    portEXIT_CRITICAL(&s_data_mux);
}

void conductivity_get_data(conductivity_data_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_data_mux);
    *out = s_data;
    portEXIT_CRITICAL(&s_data_mux);
}

float conductivity_get_value(uint8_t ch)
{
    if (ch >= COND_CHANNEL_COUNT) return NAN;
    portENTER_CRITICAL(&s_data_mux);
    bool ok = s_data.channel_ok[ch];
    float v = s_data.conductivity_uS[ch];
    portEXIT_CRITICAL(&s_data_mux);
    return ok ? v : NAN;
}
