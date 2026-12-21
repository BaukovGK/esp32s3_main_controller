/**
 * @file test_conductivity.c
 * @brief Тесты драйвера кондуктометров СЛ21-201-100Т (2 кан.) и СЛ21-101-100Т (1 кан.)
 *
 * Формат регистров по РЭ СЛ21 п. 5.16.3 (стр. 17, 0-based с 0x0000):
 *   Addr 10 (6 рег.): [X1_LO, X1_HI, t1, X2_LO, X2_HI, t2] → σ1 (FEED) + σ2 (PERM1)
 *   Addr 11 (3 рег.): [X1_LO, X1_HI, t1]                   → σ3 (PERM2)
 *   Все датчики -100Т: uint32(HI:LO) / 100.0f → µS/cm; t = int16 / 10.0f → °C.
 */
#include "unity.h"
#include "conductivity.h"

#include "mock_modbus_poller.h"
#include "board_config.h"

#include <math.h>

void setUp(void)
{
    mock_mb_reset();
    conductivity_init();
}

void tearDown(void) {}

/* 1. СЛ21-201-100Т (Slave 10), канал 1: σ1 = 12345.00 µS/cm, T1 = 25.3 °C
 *    raw_cond = 1234500 = 0x0012D644 → LO=0xD644, HI=0x0012; raw_temp = 253 = 0x00FD */
void test_cond_addr10_ch1_lo_hi_order(void)
{
    uint16_t c10[6] = {
        /* σ1 LO, HI */ 0xD644, 0x0012, /* T1 */ 0x00FD,
        /* σ2 LO, HI */ 0,      0,      /* T2 */ 0,
    };
    mock_mb_set_cond10(c10, 6);

    conductivity_update();

    conductivity_data_t data;
    conductivity_get_data(&data);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 12345.0f, data.conductivity_uS[COND_CH_FEED]);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, 25.3f, data.temperature_C[COND_CH_FEED]);
    TEST_ASSERT_TRUE(data.channel_ok[COND_CH_FEED]);
}

/* 2. СЛ21-201-100Т (Slave 10), канал 2 (смещение 3 рег.): σ2 = 100.0 µS/cm = 10000 = 0x00002710 */
void test_cond_addr10_ch2_uses_offset_3(void)
{
    uint16_t c10[6] = {
        /* σ1 */ 0xFFFF, 0xFFFF, /* T1 */ 0x0000,
        /* σ2 LO, HI */ 0x2710, 0x0000, /* T2 = 24.7°C */ 0x00F7,
    };
    mock_mb_set_cond10(c10, 6);

    conductivity_update();

    TEST_ASSERT_FLOAT_WITHIN(0.01f, 100.0f, conductivity_get_value(COND_CH_PERM1));
    conductivity_data_t data;
    conductivity_get_data(&data);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, 24.7f, data.temperature_C[COND_CH_PERM1]);
}

/* 3. СЛ21-101-100Т (Slave 11, 1 канал, строго 3 регистра): σ3 = 5.00 µS/cm = 500 = 0x01F4 */
void test_cond_addr11_single_channel_perm2(void)
{
    uint16_t c11[3] = {
        /* σ3 LO, HI */ 0x01F4, 0x0000, /* T3 = 23.5°C */ 0x00EB,
    };
    mock_mb_set_cond11(c11, 3);

    conductivity_update();

    TEST_ASSERT_FLOAT_WITHIN(0.01f, 5.0f, conductivity_get_value(COND_CH_PERM2));
    TEST_ASSERT_TRUE(isnan(conductivity_get_value(3)));  /* 4-го канала не существует */
}

/* 4. Отрицательная температура */
void test_cond_negative_temperature(void)
{
    uint16_t c10[6] = { 0, 0, 0xFFCE, 0, 0, 0 }; /* -50 raw = -5.0 °C */
    mock_mb_set_cond10(c10, 6);

    conductivity_update();

    conductivity_data_t data;
    conductivity_get_data(&data);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, -5.0f, data.temperature_C[COND_CH_FEED]);
}

/* 5. Offline addr 10 → FEED + PERM1 = NaN, PERM2 валиден */
void test_cond_offline_isolation(void)
{
    uint16_t c10[6] = { 0x2710, 0, 200, 0x03E8, 0, 200 };
    uint16_t c11[3] = { 0x01F4, 0, 200 };
    mock_mb_set_cond10(c10, 6);
    mock_mb_set_cond11(c11, 3);
    mock_mb_set_online(MB_ADDR_SL21_201, false);

    conductivity_update();

    TEST_ASSERT_TRUE(isnan(conductivity_get_value(COND_CH_FEED)));
    TEST_ASSERT_TRUE(isnan(conductivity_get_value(COND_CH_PERM1)));
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 5.0f, conductivity_get_value(COND_CH_PERM2));
}

/* 6. Все 3 канала одновременно */
void test_cond_all_3_channels_mapped(void)
{
    uint16_t c10[6] = {
        /* σ1 = 450.0 µS/cm = 45000 = 0x0000AFC8 → LO=0xAFC8, HI=0 */
        0xAFC8, 0x0000, 200,
        /* σ2 = 15.0 µS/cm = 1500 = 0x05DC */
        0x05DC, 0x0000, 210,
    };
    uint16_t c11[3] = {
        /* σ3 = 2.50 µS/cm = 250 = 0x00FA */
        0x00FA, 0x0000, 220,
    };
    mock_mb_set_cond10(c10, 6);
    mock_mb_set_cond11(c11, 3);

    conductivity_update();

    TEST_ASSERT_FLOAT_WITHIN(0.01f, 450.0f, conductivity_get_value(COND_CH_FEED));
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 15.0f,  conductivity_get_value(COND_CH_PERM1));
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 2.5f,   conductivity_get_value(COND_CH_PERM2));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_cond_addr10_ch1_lo_hi_order);
    RUN_TEST(test_cond_addr10_ch2_uses_offset_3);
    RUN_TEST(test_cond_addr11_single_channel_perm2);
    RUN_TEST(test_cond_negative_temperature);
    RUN_TEST(test_cond_offline_isolation);
    RUN_TEST(test_cond_all_3_channels_mapped);
    return UNITY_END();
}
