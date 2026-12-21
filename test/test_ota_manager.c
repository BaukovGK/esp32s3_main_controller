/**
 * @file test_ota_manager.c
 * @brief Модульные тесты сервиса сетевого обновления прошивки (ota_manager)
 */
#include "unity.h"
#include "ota_manager.h"
#include "alarm_manager.h"
#include "hal_gpio.h"
#include "mock_hal_gpio.h"
#include "mock_hal_nvs.h"

#include <stdio.h>
#include <string.h>

static bool s_plant_safe = true;
static int  s_notify_calls = 0;
static ota_status_t s_last_notified;

static bool mock_safety_cb(char *reason_buf, size_t reason_len)
{
    if (!s_plant_safe) {
        if (reason_buf && reason_len > 0) {
            snprintf(reason_buf, reason_len, "Установка в режиме AUTO");
        }
        return false;
    }
    return true;
}

static void mock_notify_cb(const ota_status_t *st)
{
    s_notify_calls++;
    if (st) {
        s_last_notified = *st;
    }
}

/* Построение синтетического бинарного образа ESP-IDF (заголовок + esp_app_desc_t + полезная нагрузка) */
static void build_fake_image(uint8_t *buf, size_t total_len,
                             uint8_t magic, uint16_t chip_id,
                             uint32_t app_magic,
                             const char *project, const char *version)
{
    memset(buf, 0xA5, total_len);
    if (total_len < OTA_HEADER_MIN_BYTES) return;

    memset(buf, 0, OTA_HEADER_MIN_BYTES);
    buf[0]  = magic;
    buf[12] = (uint8_t)(chip_id & 0xFFU);
    buf[13] = (uint8_t)((chip_id >> 8) & 0xFFU);

    buf[32] = (uint8_t)(app_magic & 0xFFU);
    buf[33] = (uint8_t)((app_magic >> 8) & 0xFFU);
    buf[34] = (uint8_t)((app_magic >> 16) & 0xFFU);
    buf[35] = (uint8_t)((app_magic >> 24) & 0xFFU);

    if (version) {
        strncpy((char *)&buf[48], version, 31);
    }
    if (project) {
        strncpy((char *)&buf[80], project, 31);
    }
}

void setUp(void)
{
    mock_nvs_reset();
    mock_hal_gpio_reset();
    hal_gpio_write_do(0x00);
    s_plant_safe = true;
    s_notify_calls = 0;
    memset(&s_last_notified, 0, sizeof(s_last_notified));

    alarm_manager_init();
    ota_manager_register_safety_cb(mock_safety_cb);
    ota_manager_register_notify_cb(mock_notify_cb);
    TEST_ASSERT_EQUAL(ESP_OK, ota_manager_init());
}

void tearDown(void) {}

static void test_valid_esp32s3_header_accepted(void)
{
    uint8_t hdr[OTA_HEADER_MIN_BYTES];
    build_fake_image(hdr, sizeof(hdr), 0xE9, OTA_CHIP_ID_ESP32S3,
                     0xABCD5432UL, "basic", "v2.2.0");

    char ver[32] = {0};
    char err[96] = {0};
    esp_err_t r = ota_validate_image_header(hdr, sizeof(hdr),
                                            OTA_CHIP_ID_ESP32S3, "basic",
                                            ver, sizeof(ver), err, sizeof(err));
    TEST_ASSERT_EQUAL(ESP_OK, r);
    TEST_ASSERT_EQUAL_STRING("v2.2.0", ver);
}

static void test_rejects_esp32p4_hmi_binary_on_controller(void)
{
    uint8_t img[512];
    build_fake_image(img, sizeof(img), 0xE9, OTA_CHIP_ID_ESP32P4,
                     0xABCD5432UL, "ro_hmi", "v2.2.0");

    char err[96] = {0};
    TEST_ASSERT_EQUAL(ESP_OK, ota_manager_begin_stream(sizeof(img), err, sizeof(err)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      ota_manager_write_chunk(img, sizeof(img), err, sizeof(err)));

    ota_status_t st;
    ota_manager_get_status(&st);
    TEST_ASSERT_EQUAL(OTA_STATE_ERROR, st.state);
    TEST_ASSERT_TRUE(strlen(st.last_error) > 0);
}

static void test_rejects_non_esp_and_wrong_project(void)
{
    uint8_t hdr[OTA_HEADER_MIN_BYTES];
    char ver[32] = {0};
    char err[96] = {0};

    /* Неверная сигнатура файла (например HTML 404) */
    build_fake_image(hdr, sizeof(hdr), '<', OTA_CHIP_ID_ESP32S3,
                     0xABCD5432UL, "basic", "v2.0");
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      ota_validate_image_header(hdr, sizeof(hdr),
                                                OTA_CHIP_ID_ESP32S3, "basic",
                                                ver, sizeof(ver), err, sizeof(err)));

    /* Верный чип ESP32-S3, но чужое имя проекта */
    build_fake_image(hdr, sizeof(hdr), 0xE9, OTA_CHIP_ID_ESP32S3,
                     0xABCD5432UL, "other_app", "v2.0");
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      ota_validate_image_header(hdr, sizeof(hdr),
                                                OTA_CHIP_ID_ESP32S3, "basic",
                                                ver, sizeof(ver), err, sizeof(err)));
}

static void test_safety_interlock_blocks_ota_when_pumps_or_sm_active(void)
{
    char err[96] = {0};

    /* 1. Аппаратная блокировка: включён хотя бы один релейный выход DO */
    hal_gpio_write_do(0x01);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ota_manager_begin_stream(1024, err, sizeof(err)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      ota_manager_start_pull("http://192.168.1.10:8088/basic.bin", err, sizeof(err)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ota_manager_rollback(err, sizeof(err)));

    /* 2. Блокировка по КА (SM_AUTO / SM_WASHING при DO == 0) */
    hal_gpio_write_do(0x00);
    s_plant_safe = false;
    ota_status_t st;
    ota_manager_get_status(&st);
    TEST_ASSERT_FALSE(st.allowed);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ota_manager_begin_stream(1024, err, sizeof(err)));

    /* 3. Если установка вышла из IDLE во время приёма прошивки — финализация обязана прервать OTA */
    s_plant_safe = true;
    uint8_t img[512];
    build_fake_image(img, sizeof(img), 0xE9, OTA_CHIP_ID_ESP32S3,
                     0xABCD5432UL, "basic", "v2.3.0");
    TEST_ASSERT_EQUAL(ESP_OK, ota_manager_begin_stream(sizeof(img), err, sizeof(err)));
    TEST_ASSERT_EQUAL(ESP_OK, ota_manager_write_chunk(img, sizeof(img), err, sizeof(err)));

    s_plant_safe = false; /* оператор запустил установку до завершения OTA */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ota_manager_finish_stream(false, err, sizeof(err)));
    ota_manager_get_status(&st);
    TEST_ASSERT_EQUAL(OTA_STATE_ERROR, st.state);
}

static void test_fragmented_small_chunks_stream_succeeds(void)
{
    uint8_t img[1024];
    build_fake_image(img, sizeof(img), 0xE9, OTA_CHIP_ID_ESP32S3,
                     0xABCD5432UL, "basic", "v2.4.1");

    char err[96] = {0};
    TEST_ASSERT_EQUAL(ESP_OK, ota_manager_begin_stream(sizeof(img), err, sizeof(err)));

    /* Подаём мелкими фрагментами по 64 байта (пересекая границу 288-байтного заголовка) */
    for (size_t off = 0; off < sizeof(img); off += 64) {
        TEST_ASSERT_EQUAL(ESP_OK, ota_manager_write_chunk(img + off, 64, err, sizeof(err)));
    }

    TEST_ASSERT_EQUAL(ESP_OK, ota_manager_finish_stream(true, err, sizeof(err)));

    ota_status_t st;
    ota_manager_get_status(&st);
    TEST_ASSERT_EQUAL(OTA_STATE_REBOOTING, st.state);
    TEST_ASSERT_EQUAL_UINT8(100, st.progress_pct);
    TEST_ASSERT_EQUAL_UINT32(sizeof(img), st.bytes_written);
    TEST_ASSERT_EQUAL_STRING("v2.4.1", st.target_version);
    TEST_ASSERT_TRUE(s_notify_calls >= 2);
}

static void test_rejects_oversized_and_concurrent_sessions(void)
{
    char err[96] = {0};
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE,
                      ota_manager_begin_stream(OTA_MAX_IMAGE_SIZE + 1U, err, sizeof(err)));

    TEST_ASSERT_EQUAL(ESP_OK, ota_manager_begin_stream(1024, err, sizeof(err)));
    /* Повторный запуск во время активной сессии должен отклоняться */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, ota_manager_begin_stream(1024, err, sizeof(err)));
    ota_manager_abort_stream("cancelled");
}

static void test_pull_url_validation(void)
{
    char err[96] = {0};
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ota_manager_start_pull(NULL, err, sizeof(err)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, ota_manager_start_pull("", err, sizeof(err)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      ota_manager_start_pull("ftp://192.168.1.10/basic.bin", err, sizeof(err)));

    TEST_ASSERT_EQUAL(ESP_OK,
                      ota_manager_start_pull("http://192.168.1.10:8088/basic.bin", err, sizeof(err)));
    ota_status_t st;
    ota_manager_get_status(&st);
    TEST_ASSERT_EQUAL(OTA_STATE_PULLING, st.state);
    ota_manager_abort_stream("stop pull test");
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_valid_esp32s3_header_accepted);
    RUN_TEST(test_rejects_esp32p4_hmi_binary_on_controller);
    RUN_TEST(test_rejects_non_esp_and_wrong_project);
    RUN_TEST(test_safety_interlock_blocks_ota_when_pumps_or_sm_active);
    RUN_TEST(test_fragmented_small_chunks_stream_succeeds);
    RUN_TEST(test_rejects_oversized_and_concurrent_sessions);
    RUN_TEST(test_pull_url_validation);
    return UNITY_END();
}
