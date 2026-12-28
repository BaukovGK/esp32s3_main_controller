/**
 * @file test_power_meter.c
 * @brief Тесты драйвера вводного трёхфазного счётчика KWS-306L (Slave 20, 50 рег. 0x000E..0x003F)
 */
#include "unity.h"
#include "power_meter.h"

#include "mock_modbus_poller.h"
#include "board_config.h"

#include <math.h>
#include <string.h>

static void put_u32_be(uint16_t *r, uint32_t val)
{
    r[0] = (uint16_t)(val >> 16);
    r[1] = (uint16_t)(val & 0xFFFF);
}

/* Заполнить 50-регистровый блок KWS-306L (0x000E..0x003F) реалистичными 3-фазными данными */
static void fill_3phase_typical(uint16_t *regs)
{
    memset(regs, 0, sizeof(uint16_t) * CID_KWS_REG_COUNT);
    /* Ua=221.50 В, Ub=223.00 В, Uc=219.80 В (×100) */
    regs[0] = 22150;
    regs[1] = 22300;
    regs[2] = 21980;
    /* Ia=4.500 А, Ib=4.200 А, Ic=4.800 А (uint32 ×1000) */
    put_u32_be(&regs[3], 4500);
    put_u32_be(&regs[5], 4200);
    put_u32_be(&regs[7], 4800);
    /* P_total = 2890.5 Вт (uint32 ×10 = 28905) */
    put_u32_be(&regs[9], 28905);
    /* Pa=965.0 Вт, Pb=915.5 Вт, Pc=1010.0 Вт */
    put_u32_be(&regs[11], 9650);
    put_u32_be(&regs[13], 9155);
    put_u32_be(&regs[15], 10100);
    /* PF = 0.965 (×1000), Freq = 50.02 Гц (×100) */
    regs[33] = 965;
    regs[37] = 5002;
    /* E_total = 1234.56 кВт·ч (uint32 ×100 = 123456 — проверяет >655.35 кВт·ч!) */
    put_u32_be(&regs[38], 123456);
    put_u32_be(&regs[40], 41000);  /* Ea = 410.00 кВт·ч */
    put_u32_be(&regs[42], 41256);  /* Eb = 412.56 кВт·ч */
    put_u32_be(&regs[44], 41200);  /* Ec = 412.00 кВт·ч */
    /* Temp = 42 °C, Alarm = 0, Relay = 1 */
    regs[46] = 42;
    regs[48] = 0;
    regs[49] = 1;
}

void setUp(void)
{
    mock_mb_reset();
    power_meter_init();
}

void tearDown(void) {}

/* 1. Полное чтение всех 3 фаз и накопленной энергии > 655.35 кВт·ч (32-bit Big-Endian) */
void test_pm_3phase_full_snapshot(void)
{
    uint16_t regs[CID_KWS_REG_COUNT];
    fill_3phase_typical(regs);
    mock_mb_set_kws_mains(regs, CID_KWS_REG_COUNT);

    power_meter_update();

    power_meter_data_t d;
    power_meter_get_data(&d);
    TEST_ASSERT_TRUE(d.online);
    TEST_ASSERT_TRUE(d.valid);
    TEST_ASSERT_TRUE(d.relay_closed);

    TEST_ASSERT_FLOAT_WITHIN(0.02f, 221.50f, d.voltage_V[0]);
    TEST_ASSERT_FLOAT_WITHIN(0.02f, 223.00f, d.voltage_V[1]);
    TEST_ASSERT_FLOAT_WITHIN(0.02f, 219.80f, d.voltage_V[2]);

    TEST_ASSERT_FLOAT_WITHIN(0.002f, 4.500f, d.current_A[0]);
    TEST_ASSERT_FLOAT_WITHIN(0.002f, 4.200f, d.current_A[1]);
    TEST_ASSERT_FLOAT_WITHIN(0.002f, 4.800f, d.current_A[2]);

    TEST_ASSERT_FLOAT_WITHIN(0.1f, 2890.5f,  d.power_total_W);
    TEST_ASSERT_FLOAT_WITHIN(0.02f, 1234.56f, d.energy_total_kWh);
    TEST_ASSERT_FLOAT_WITHIN(0.02f, 50.02f,  d.frequency_Hz);
    TEST_ASSERT_FLOAT_WITHIN(0.002f, 0.965f, d.power_factor);
    TEST_ASSERT_FLOAT_WITHIN(0.5f, 42.0f,    d.temperature_C);

    TEST_ASSERT_FLOAT_WITHIN(0.02f, 221.50f, power_meter_get_phase_voltage(0));
    TEST_ASSERT_FLOAT_WITHIN(0.02f, 1234.56f, power_meter_get_total_energy());
    TEST_ASSERT_TRUE(isnan(power_meter_get_phase_voltage(3)));
}

/* 2. Offline счётчика → valid=false, все геттеры возвращают NaN */
void test_pm_offline_yields_nan(void)
{
    uint16_t regs[CID_KWS_REG_COUNT];
    fill_3phase_typical(regs);
    mock_mb_set_kws_mains(regs, CID_KWS_REG_COUNT);
    mock_mb_set_online(MB_ADDR_KWS_MAINS, false);

    power_meter_update();

    TEST_ASSERT_FALSE(power_meter_is_online());
    TEST_ASSERT_TRUE(isnan(power_meter_get_phase_voltage(0)));
    TEST_ASSERT_TRUE(isnan(power_meter_get_total_power()));
    TEST_ASSERT_TRUE(isnan(power_meter_get_total_energy()));
    TEST_ASSERT_TRUE(isnan(power_meter_get_temperature()));
}

/* 3. До первого опроса → valid=false, геттеры NaN */
void test_pm_no_first_poll_yields_nan(void)
{
    power_meter_update();
    TEST_ASSERT_FALSE(power_meter_is_online());
    TEST_ASSERT_TRUE(isnan(power_meter_get_phase_voltage(1)));
    TEST_ASSERT_TRUE(isnan(power_meter_get_total_energy()));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_pm_3phase_full_snapshot);
    RUN_TEST(test_pm_offline_yields_nan);
    RUN_TEST(test_pm_no_first_poll_yields_nan);
    return UNITY_END();
}
