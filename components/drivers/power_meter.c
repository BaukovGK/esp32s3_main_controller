/**
 * @file power_meter.c
 * @brief Драйвер вводного трёхфазного счётчика электроэнергии KWS-306L (Slave 20)
 *
 * Читает блок 50 регистров 0x000E..0x003F через modbus_poller_get_kws_mains_raw().
 * Смещения от mb_reg_start = 0x000E (14):
 *   0..2   (0x000E..0x0010): Ua, Ub, Uc       (uint16 × 0.01 В)
 *   3..8   (0x0011..0x0016): Ia, Ib, Ic       (3 × uint32 HI:LO × 0.001 А)
 *   9..10  (0x0017..0x0018): P_total          (uint32 HI:LO × 0.1 Вт)
 *   11..16 (0x0019..0x001E): Pa, Pb, Pc       (3 × uint32 HI:LO × 0.1 Вт)
 *   33     (0x002F):         PF_total         (uint16 × 0.001)
 *   37     (0x0033):         Frequency        (uint16 × 0.01 Гц)
 *   38..39 (0x0034..0x0035): E_total          (uint32 HI:LO × 0.01 кВт·ч)
 *   40..45 (0x0036..0x003B): Ea, Eb, Ec       (3 × uint32 HI:LO × 0.01 кВт·ч)
 *   46     (0x003C):         Temperature      (int16 × 1.0 °C)
 *   48     (0x003E):         Alarm bitmask    (uint16)
 *   49     (0x003F):         Relay state      (uint16: 0=OFF, 1=ON)
 */
#include "power_meter.h"
#include "modbus_poller.h"
#include "board_config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include <string.h>
#include <math.h>

static const char *TAG = "kws_drv";

/* --- Смещения регистров от mb_reg_start = 0x000E --- */
#define KWS_OFF_UA          0   /* 0x000E */
#define KWS_OFF_IA_HI       3   /* 0x0011 (шаг 2 рег. на фазу) */
#define KWS_OFF_PTOT_HI     9   /* 0x0017 */
#define KWS_OFF_PA_HI       11  /* 0x0019 (шаг 2 рег. на фазу) */
#define KWS_OFF_PF_TOT      33  /* 0x002F */
#define KWS_OFF_FREQ        37  /* 0x0033 */
#define KWS_OFF_ETOT_HI     38  /* 0x0034 */
#define KWS_OFF_EA_HI       40  /* 0x0036 (шаг 2 рег. на фазу) */
#define KWS_OFF_TEMP        46  /* 0x003C */
#define KWS_OFF_ALARM       48  /* 0x003E */
#define KWS_OFF_RELAY       49  /* 0x003F */

/* --- Коэффициенты пересчёта --- */
#define KWS_SCALE_VOLTAGE   0.01f
#define KWS_SCALE_CURRENT   0.001f
#define KWS_SCALE_POWER     0.1f
#define KWS_SCALE_PF        0.001f
#define KWS_SCALE_FREQ      0.01f
#define KWS_SCALE_ENERGY    0.01f
#define KWS_SCALE_TEMP      1.0f

static power_meter_data_t s_data;
static portMUX_TYPE s_data_mux = portMUX_INITIALIZER_UNLOCKED;

static inline uint32_t u32_hi_lo(const uint16_t *r)
{
    return ((uint32_t)r[0] << 16) | (uint32_t)r[1];
}

void power_meter_init(void)
{
    portENTER_CRITICAL(&s_data_mux);
    memset(&s_data, 0, sizeof(s_data));
    portEXIT_CRITICAL(&s_data_mux);
    ESP_LOGI(TAG, "Драйвер вводного 3-фазного счётчика KWS-306L инициализирован (slave=%d)",
             MB_ADDR_KWS_MAINS);
}

void power_meter_update(void)
{
    uint16_t regs[CID_KWS_REG_COUNT];
    esp_err_t err = modbus_poller_get_kws_mains_raw(regs, CID_KWS_REG_COUNT);
    bool online = modbus_poller_is_device_online(MB_ADDR_KWS_MAINS);
    bool valid  = online && (err == ESP_OK);

    power_meter_data_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.online = online;
    snap.valid  = valid;

    if (valid) {
        for (int p = 0; p < PM_PHASE_COUNT; p++) {
            snap.voltage_V[p]        = (float)regs[KWS_OFF_UA + p] * KWS_SCALE_VOLTAGE;
            snap.current_A[p]        = (float)u32_hi_lo(&regs[KWS_OFF_IA_HI + p * 2]) * KWS_SCALE_CURRENT;
            snap.power_W[p]          = (float)u32_hi_lo(&regs[KWS_OFF_PA_HI + p * 2]) * KWS_SCALE_POWER;
            snap.energy_phase_kWh[p] = (float)u32_hi_lo(&regs[KWS_OFF_EA_HI + p * 2]) * KWS_SCALE_ENERGY;
        }
        snap.power_total_W    = (float)u32_hi_lo(&regs[KWS_OFF_PTOT_HI]) * KWS_SCALE_POWER;
        snap.energy_total_kWh = (float)u32_hi_lo(&regs[KWS_OFF_ETOT_HI]) * KWS_SCALE_ENERGY;
        snap.power_factor     = (float)regs[KWS_OFF_PF_TOT] * KWS_SCALE_PF;
        snap.frequency_Hz     = (float)regs[KWS_OFF_FREQ] * KWS_SCALE_FREQ;
        snap.temperature_C    = (float)((int16_t)regs[KWS_OFF_TEMP]) * KWS_SCALE_TEMP;
        snap.alarm_flags      = regs[KWS_OFF_ALARM];
        snap.relay_closed     = (regs[KWS_OFF_RELAY] != 0);
    }

    portENTER_CRITICAL(&s_data_mux);
    s_data = snap;
    portEXIT_CRITICAL(&s_data_mux);
}

void power_meter_get_data(power_meter_data_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_data_mux);
    *out = s_data;
    portEXIT_CRITICAL(&s_data_mux);
}

float power_meter_get_phase_voltage(uint8_t phase)
{
    if (phase >= PM_PHASE_COUNT) return NAN;
    portENTER_CRITICAL(&s_data_mux);
    float v = s_data.valid ? s_data.voltage_V[phase] : NAN;
    portEXIT_CRITICAL(&s_data_mux);
    return v;
}

float power_meter_get_phase_current(uint8_t phase)
{
    if (phase >= PM_PHASE_COUNT) return NAN;
    portENTER_CRITICAL(&s_data_mux);
    float v = s_data.valid ? s_data.current_A[phase] : NAN;
    portEXIT_CRITICAL(&s_data_mux);
    return v;
}

float power_meter_get_total_power(void)
{
    portENTER_CRITICAL(&s_data_mux);
    float v = s_data.valid ? s_data.power_total_W : NAN;
    portEXIT_CRITICAL(&s_data_mux);
    return v;
}

float power_meter_get_total_energy(void)
{
    portENTER_CRITICAL(&s_data_mux);
    float v = s_data.valid ? s_data.energy_total_kWh : NAN;
    portEXIT_CRITICAL(&s_data_mux);
    return v;
}

float power_meter_get_frequency(void)
{
    portENTER_CRITICAL(&s_data_mux);
    float v = s_data.valid ? s_data.frequency_Hz : NAN;
    portEXIT_CRITICAL(&s_data_mux);
    return v;
}

float power_meter_get_temperature(void)
{
    portENTER_CRITICAL(&s_data_mux);
    float v = s_data.valid ? s_data.temperature_C : NAN;
    portEXIT_CRITICAL(&s_data_mux);
    return v;
}

bool power_meter_is_online(void)
{
    portENTER_CRITICAL(&s_data_mux);
    bool on = s_data.online;
    portEXIT_CRITICAL(&s_data_mux);
    return on;
}
