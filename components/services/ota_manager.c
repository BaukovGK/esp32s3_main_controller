/**
 * @file ota_manager.c
 * @brief Реализация сервиса OTA для контроллера ESP32-S3 с промышленными блокировками
 */
#include "ota_manager.h"
#include "alarm_manager.h"
#include "hal_gpio.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#ifdef ESP_PLATFORM
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "esp_image_format.h"
#include "esp_http_client.h"
#include "esp_system.h"
#endif

#include <stdio.h>
#include <string.h>

static const char *TAG = "ota";

/* Константы бинарного формата ESP-IDF (совпадают с esp_image_format.h / esp_app_format.h) */
#define IMG_MAGIC_BYTE           0xE9U
#define IMG_CHIP_ID_OFFSET       12U
#define APP_DESC_OFFSET          32U
#define APP_DESC_MAGIC_WORD      0xABCD5432UL
#define APP_DESC_VERSION_OFFSET  (APP_DESC_OFFSET + 16U)
#define APP_DESC_PROJECT_OFFSET  (APP_DESC_OFFSET + 48U)

/* Тайминги безопасности */
#define OTA_LOCK_TIMEOUT_MS      200U
#define OTA_BOOT_VERIFY_DELAY_US (10ULL * 1000000ULL)  /* 10 с стабильной работы до отмены автоотката */
#define OTA_REBOOT_DELAY_US      (1500ULL * 1000ULL)   /* 1.5 с для отправки HTTP 200 и MQTT статуса */
#define OTA_PULL_TASK_STACK      8192U
#define OTA_PULL_TASK_PRIO       3U
#define OTA_PULL_CHUNK_SIZE      4096U
#define OTA_URL_MAX_LEN          256U

/* Защита состояния (snapshot pattern + конечный таймаут mutex для операций flash) */
static portMUX_TYPE      s_status_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_op_lock    = NULL;

static ota_status_t          s_status;
static ota_safety_check_fn_t s_safety_cb = NULL;
static ota_notify_cb_t       s_notify_cb = NULL;
static char                  s_expected_project[32] = "";

/* Буфер накопления первых 288 байт образа до начала стирания flash */
static uint8_t  s_hdr_buf[OTA_HEADER_MIN_BYTES];
static size_t   s_hdr_len       = 0;
static bool     s_hdr_validated = false;
static bool     s_stream_open   = false;
static uint8_t  s_last_notified_pct = 0;

#ifdef ESP_PLATFORM
static esp_ota_handle_t        s_ota_handle   = 0;
static const esp_partition_t  *s_update_part  = NULL;
static esp_timer_handle_t      s_verify_timer = NULL;
static esp_timer_handle_t      s_reboot_timer = NULL;
static char                    s_pull_url[OTA_URL_MAX_LEN];
#else
/* Состояние для host-тестов (без реальной SPI Flash) */
static bool     s_host_flash_begun     = false;
static uint32_t s_host_flashed_bytes   = 0;
static bool     s_host_rollback_avail  = true;
static bool     s_host_pending_verify  = false;
#endif

/* --- Вспомогательные функции --- */

static void set_err_msg(char *err_buf, size_t err_len, const char *msg)
{
    if (err_buf && err_len > 0) {
        snprintf(err_buf, err_len, "%s", msg ? msg : "unknown error");
    }
}

static void emit_notify(void)
{
    if (!s_notify_cb) return;
    ota_status_t snap;
    ota_manager_get_status(&snap);
    s_notify_cb(&snap);
}

static void update_last_error(const char *msg, bool set_error_state)
{
    portENTER_CRITICAL(&s_status_mux);
    if (set_error_state) {
        s_status.state = OTA_STATE_ERROR;
    }
    snprintf(s_status.last_error, sizeof(s_status.last_error), "%s", msg ? msg : "");
    portEXIT_CRITICAL(&s_status_mux);
}

const char *ota_state_str(ota_state_t st)
{
    switch (st) {
    case OTA_STATE_IDLE:      return "idle";
    case OTA_STATE_RECEIVING: return "receiving";
    case OTA_STATE_PULLING:   return "pulling";
    case OTA_STATE_VERIFYING: return "verifying";
    case OTA_STATE_REBOOTING: return "rebooting";
    case OTA_STATE_ERROR:     return "error";
    default:                  return "unknown";
    }
}

/* --- Проверка технологической безопасности --- */

bool ota_manager_is_allowed(char *reason_buf, size_t reason_len)
{
    /* Базовая аппаратная защита: все дискретные выходы (насосы, ТЭН, дозатор) должны быть выключены */
    uint8_t do_mask = hal_gpio_read_do_state();
    if (do_mask != 0) {
        if (reason_buf && reason_len > 0) {
            snprintf(reason_buf, reason_len,
                     "OTA заблокировано: активны релейные выходы (DO=0x%02X)", do_mask);
        }
        return false;
    }

    /* Проверка состояния технологического КА (регистрируется из app_main) */
    if (s_safety_cb) {
        if (!s_safety_cb(reason_buf, reason_len)) {
            return false;
        }
    }

    if (reason_buf && reason_len > 0) {
        reason_buf[0] = '\0';
    }
    return true;
}

/* --- Валидация бинарного заголовка ESP-IDF --- */

esp_err_t ota_validate_image_header(const uint8_t *hdr, size_t len,
                                    uint16_t expected_chip_id,
                                    const char *expected_project,
                                    char *out_version, size_t ver_len,
                                    char *err_buf, size_t err_len)
{
    if (!hdr || len < OTA_HEADER_MIN_BYTES) {
        set_err_msg(err_buf, err_len, "Недостаточный размер заголовка прошивки (< 288 байт)");
        return ESP_ERR_INVALID_SIZE;
    }

    if (hdr[0] != IMG_MAGIC_BYTE) {
        set_err_msg(err_buf, err_len, "Неверный формат файла: отсутствует сигнатура образа ESP (0xE9)");
        return ESP_ERR_INVALID_ARG;
    }

    uint16_t chip_id = (uint16_t)hdr[IMG_CHIP_ID_OFFSET] |
                       ((uint16_t)hdr[IMG_CHIP_ID_OFFSET + 1U] << 8);
    if (expected_chip_id != 0 && chip_id != expected_chip_id) {
        if (err_buf && err_len > 0) {
            snprintf(err_buf, err_len,
                     "Образ собран для другого МК (chip_id=0x%04X, ожидался 0x%04X)",
                     chip_id, expected_chip_id);
        }
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t app_magic = (uint32_t)hdr[APP_DESC_OFFSET] |
                         ((uint32_t)hdr[APP_DESC_OFFSET + 1U] << 8) |
                         ((uint32_t)hdr[APP_DESC_OFFSET + 2U] << 16) |
                         ((uint32_t)hdr[APP_DESC_OFFSET + 3U] << 24);
    if (app_magic != APP_DESC_MAGIC_WORD) {
        set_err_msg(err_buf, err_len, "Повреждён дескриптор esp_app_desc_t (неверный magic_word)");
        return ESP_ERR_INVALID_ARG;
    }

    char proj[33];
    memcpy(proj, &hdr[APP_DESC_PROJECT_OFFSET], 32);
    proj[32] = '\0';

    if (expected_project && expected_project[0] != '\0' &&
        strncmp(proj, expected_project, 32) != 0) {
        if (err_buf && err_len > 0) {
            snprintf(err_buf, err_len,
                     "Чужой проект прошивки ('%s', ожидался '%s')",
                     proj, expected_project);
        }
        return ESP_ERR_INVALID_ARG;
    }

    char ver[33];
    memcpy(ver, &hdr[APP_DESC_VERSION_OFFSET], 32);
    ver[32] = '\0';
    if (out_version && ver_len > 0) {
        snprintf(out_version, ver_len, "%s", ver);
    }

    return ESP_OK;
}

/* --- Таймеры подтверждения загрузки и безопасной перезагрузки (target) --- */

#ifdef ESP_PLATFORM
static void boot_verify_timer_cb(void *arg)
{
    (void)arg;
    ota_manager_confirm_boot();
}

static void reboot_timer_cb(void *arg)
{
    (void)arg;
    /* Двойная страховка перед перезагрузкой МК: гарантированно обесточиваем все DO */
    hal_gpio_write_do(0x00);
    ESP_LOGW(TAG, "Перезагрузка МК для загрузки обновлённой прошивки...");
    esp_restart();
}
#endif

esp_err_t ota_manager_confirm_boot(void)
{
#ifdef ESP_PLATFORM
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    if (running && esp_ota_get_state_partition(running, &ota_state) == ESP_OK) {
        if (ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
            esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
            if (err == ESP_OK) {
                portENTER_CRITICAL(&s_status_mux);
                s_status.pending_verify = false;
                s_status.rollback_available = esp_ota_check_rollback_is_possible();
                portEXIT_CRITICAL(&s_status_mux);
                ESP_LOGI(TAG, "Новая прошивка подтверждена (rollback отменён), раздел: %s",
                         running->label);
                alarm_raise(ALARM_OTA_SUCCESS, ALARM_CAT_INFO, 1.0f);
                emit_notify();
                return ESP_OK;
            }
            ESP_LOGE(TAG, "Ошибка подтверждения прошивки: %s", esp_err_to_name(err));
            return err;
        }
    }
    portENTER_CRITICAL(&s_status_mux);
    s_status.pending_verify = false;
    portEXIT_CRITICAL(&s_status_mux);
    return ESP_OK;
#else
    s_host_pending_verify = false;
    portENTER_CRITICAL(&s_status_mux);
    s_status.pending_verify = false;
    portEXIT_CRITICAL(&s_status_mux);
    return ESP_OK;
#endif
}

/* --- Инициализация и регистрация callback'ов --- */

esp_err_t ota_manager_init(void)
{
    if (s_op_lock == NULL) {
        s_op_lock = xSemaphoreCreateMutex();
        if (s_op_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    portENTER_CRITICAL(&s_status_mux);
    memset(&s_status, 0, sizeof(s_status));
    s_status.state = OTA_STATE_IDLE;
    portEXIT_CRITICAL(&s_status_mux);

    s_hdr_len       = 0;
    s_hdr_validated = false;
    s_stream_open   = false;
    s_last_notified_pct = 0;

#ifdef ESP_PLATFORM
    const esp_app_desc_t *desc = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);

    if (desc) {
        snprintf(s_expected_project, sizeof(s_expected_project), "%s", desc->project_name);
        snprintf(s_status.running_version, sizeof(s_status.running_version), "%s", desc->version);
        snprintf(s_status.build_date, sizeof(s_status.build_date), "%s %s", desc->date, desc->time);
    }
    if (running) {
        snprintf(s_status.running_partition, sizeof(s_status.running_partition), "%s", running->label);
    }
    if (next) {
        snprintf(s_status.next_partition, sizeof(s_status.next_partition), "%s", next->label);
    }
    s_status.rollback_available = esp_ota_check_rollback_is_possible();

    /* Проверяем, загрузились ли мы впервые после OTA (PENDING_VERIFY) */
    esp_ota_img_states_t img_state = ESP_OTA_IMG_UNDEFINED;
    if (running && esp_ota_get_state_partition(running, &img_state) == ESP_OK &&
        img_state == ESP_OTA_IMG_PENDING_VERIFY) {
        s_status.pending_verify = true;
        ESP_LOGW(TAG, "Загружен новый OTA-образ (%s, слот %s) — запуск 10с самодиагностики...",
                 s_status.running_version, s_status.running_partition);

        const esp_timer_create_args_t verify_args = {
            .callback = &boot_verify_timer_cb,
            .name = "ota_verify"
        };
        if (s_verify_timer == NULL && esp_timer_create(&verify_args, &s_verify_timer) == ESP_OK) {
            esp_timer_start_once(s_verify_timer, OTA_BOOT_VERIFY_DELAY_US);
        }
    }

    const esp_timer_create_args_t reboot_args = {
        .callback = &reboot_timer_cb,
        .name = "ota_reboot"
    };
    if (s_reboot_timer == NULL) {
        esp_timer_create(&reboot_args, &s_reboot_timer);
    }

    ESP_LOGI(TAG, "OTA инициализирован: версия=%s, активный=%s, резервный=%s, rollback=%s",
             s_status.running_version, s_status.running_partition, s_status.next_partition,
             s_status.rollback_available ? "да" : "нет");
#else
    snprintf(s_expected_project, sizeof(s_expected_project), "basic");
    snprintf(s_status.running_version, sizeof(s_status.running_version), "v1.0.0-test");
    snprintf(s_status.running_partition, sizeof(s_status.running_partition), "ota_0");
    snprintf(s_status.next_partition, sizeof(s_status.next_partition), "ota_1");
    snprintf(s_status.build_date, sizeof(s_status.build_date), "2026-12-21 00:00:00");
    s_status.rollback_available = s_host_rollback_avail;
    s_status.pending_verify     = s_host_pending_verify;
    s_host_flash_begun          = false;
    s_host_flashed_bytes        = 0;
#endif

    return ESP_OK;
}

void ota_manager_register_safety_cb(ota_safety_check_fn_t cb)
{
    s_safety_cb = cb;
}

void ota_manager_register_notify_cb(ota_notify_cb_t cb)
{
    s_notify_cb = cb;
}

void ota_manager_get_status(ota_status_t *out)
{
    if (!out) return;
    bool allowed_now = ota_manager_is_allowed(NULL, 0);

    portENTER_CRITICAL(&s_status_mux);
    *out = s_status;
    out->allowed = allowed_now &&
                   (s_status.state == OTA_STATE_IDLE || s_status.state == OTA_STATE_ERROR);
    portEXIT_CRITICAL(&s_status_mux);
}

/* --- Внутренняя потоковая запись (вызывается при удержании или захвате s_op_lock) --- */

static esp_err_t begin_stream_internal(ota_state_t initial_state, uint32_t total_bytes,
                                       char *err_buf, size_t err_len)
{
    if (total_bytes > OTA_MAX_IMAGE_SIZE) {
        set_err_msg(err_buf, err_len, "Размер файла превышает размер OTA-раздела (3 МБ)");
        update_last_error("Размер файла > 3 МБ", true);
        return ESP_ERR_INVALID_SIZE;
    }

    char reason[96] = {0};
    if (!ota_manager_is_allowed(reason, sizeof(reason))) {
        set_err_msg(err_buf, err_len, reason);
        update_last_error(reason, false);
        return ESP_ERR_INVALID_STATE;
    }

    if (s_stream_open ||
        s_status.state == OTA_STATE_RECEIVING ||
        s_status.state == OTA_STATE_PULLING ||
        s_status.state == OTA_STATE_VERIFYING ||
        s_status.state == OTA_STATE_REBOOTING) {
        set_err_msg(err_buf, err_len, "Обновление OTA уже выполняется");
        return ESP_ERR_INVALID_STATE;
    }

#ifdef ESP_PLATFORM
    s_update_part = esp_ota_get_next_update_partition(NULL);
    if (!s_update_part) {
        set_err_msg(err_buf, err_len, "Не найден целевой раздел OTA (проверьте partitions.csv)");
        update_last_error("Нет раздела ota_0/ota_1", true);
        return ESP_ERR_NOT_FOUND;
    }
    s_ota_handle = 0;
#else
    s_host_flash_begun   = false;
    s_host_flashed_bytes = 0;
#endif

    s_hdr_len           = 0;
    s_hdr_validated     = false;
    s_stream_open       = true;
    s_last_notified_pct = 0;

    portENTER_CRITICAL(&s_status_mux);
    s_status.state             = initial_state;
    s_status.progress_pct      = 0;
    s_status.bytes_written     = 0;
    s_status.total_bytes       = total_bytes;
    s_status.target_version[0] = '\0';
    s_status.last_error[0]     = '\0';
#ifdef ESP_PLATFORM
    snprintf(s_status.next_partition, sizeof(s_status.next_partition), "%s", s_update_part->label);
#endif
    portEXIT_CRITICAL(&s_status_mux);

    alarm_raise(ALARM_OTA_STARTED, ALARM_CAT_INFO, (float)total_bytes);
    emit_notify();
    return ESP_OK;
}

esp_err_t ota_manager_begin_stream(uint32_t total_bytes, char *err_buf, size_t err_len)
{
    if (!s_op_lock || xSemaphoreTake(s_op_lock, pdMS_TO_TICKS(OTA_LOCK_TIMEOUT_MS)) != pdTRUE) {
        set_err_msg(err_buf, err_len, "Таймаут блокировки менеджера OTA");
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t r = begin_stream_internal(OTA_STATE_RECEIVING, total_bytes, err_buf, err_len);
    xSemaphoreGive(s_op_lock);
    return r;
}

static void abort_stream_locked(const char *reason)
{
#ifdef ESP_PLATFORM
    if (s_ota_handle != 0) {
        esp_ota_abort(s_ota_handle);
        s_ota_handle = 0;
    }
    s_update_part = NULL;
#else
    s_host_flash_begun = false;
#endif
    s_stream_open   = false;
    s_hdr_len       = 0;
    s_hdr_validated = false;

    update_last_error(reason ? reason : "OTA прервано", true);
    alarm_raise(ALARM_OTA_FAILED, ALARM_CAT_WARNING, 0.0f);
    emit_notify();
}

void ota_manager_abort_stream(const char *reason)
{
    if (!s_op_lock || xSemaphoreTake(s_op_lock, pdMS_TO_TICKS(OTA_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return;
    }
    if (s_stream_open) {
        abort_stream_locked(reason);
    }
    xSemaphoreGive(s_op_lock);
}

static esp_err_t flash_write_raw(const void *data, size_t len, char *err_buf, size_t err_len)
{
#ifdef ESP_PLATFORM
    if (s_ota_handle == 0) {
        esp_err_t err = esp_ota_begin(s_update_part, OTA_WITH_SEQUENTIAL_WRITES, &s_ota_handle);
        if (err != ESP_OK) {
            if (err_buf && err_len > 0) {
                snprintf(err_buf, err_len, "esp_ota_begin failed: %s", esp_err_to_name(err));
            }
            return err;
        }
    }
    esp_err_t err = esp_ota_write(s_ota_handle, data, len);
    if (err != ESP_OK) {
        if (err_buf && err_len > 0) {
            snprintf(err_buf, err_len, "esp_ota_write failed: %s", esp_err_to_name(err));
        }
        return err;
    }
#else
    (void)data;
    (void)err_buf;
    (void)err_len;
    s_host_flash_begun = true;
    s_host_flashed_bytes += (uint32_t)len;
#endif
    return ESP_OK;
}

esp_err_t ota_manager_write_chunk(const void *data, size_t len, char *err_buf, size_t err_len)
{
    if (!data && len > 0) {
        set_err_msg(err_buf, err_len, "Пустой указатель данных чанка");
        return ESP_ERR_INVALID_ARG;
    }
    if (len == 0) {
        return ESP_OK;
    }
    if (!s_op_lock || xSemaphoreTake(s_op_lock, pdMS_TO_TICKS(OTA_LOCK_TIMEOUT_MS)) != pdTRUE) {
        set_err_msg(err_buf, err_len, "Таймаут блокировки менеджера OTA");
        return ESP_ERR_TIMEOUT;
    }

    if (!s_stream_open) {
        xSemaphoreGive(s_op_lock);
        set_err_msg(err_buf, err_len, "Сессия OTA не открыта");
        return ESP_ERR_INVALID_STATE;
    }

    /* Проверяем непревышение лимита 3 МБ */
    if (s_status.bytes_written + (uint32_t)len > OTA_MAX_IMAGE_SIZE) {
        abort_stream_locked("Превышен максимальный размер раздела OTA (3 МБ)");
        xSemaphoreGive(s_op_lock);
        set_err_msg(err_buf, err_len, "Превышен максимальный размер раздела OTA (3 МБ)");
        return ESP_ERR_INVALID_SIZE;
    }

    const uint8_t *bytes = (const uint8_t *)data;
    size_t offset = 0;

    /* Шаг 1: накапливаем первые 288 байт и проверяем заголовок ДО начала записи во flash */
    if (!s_hdr_validated) {
        size_t need = OTA_HEADER_MIN_BYTES - s_hdr_len;
        size_t take = (len < need) ? len : need;
        memcpy(s_hdr_buf + s_hdr_len, bytes, take);
        s_hdr_len += take;
        offset    += take;

        if (s_hdr_len == OTA_HEADER_MIN_BYTES) {
            char target_ver[32] = {0};
            char local_err[96]  = {0};
            esp_err_t verr = ota_validate_image_header(
                s_hdr_buf, OTA_HEADER_MIN_BYTES,
                OTA_CHIP_ID_ESP32S3, s_expected_project,
                target_ver, sizeof(target_ver),
                local_err, sizeof(local_err));
            if (verr != ESP_OK) {
                abort_stream_locked(local_err);
                xSemaphoreGive(s_op_lock);
                set_err_msg(err_buf, err_len, local_err);
                return verr;
            }

            portENTER_CRITICAL(&s_status_mux);
            snprintf(s_status.target_version, sizeof(s_status.target_version), "%s", target_ver);
            portEXIT_CRITICAL(&s_status_mux);

            ESP_LOGI(TAG, "Заголовок образа валиден: проект=%s, новая версия=%s",
                     s_expected_project, target_ver);

            /* Сбрасываем проверенный буфер заголовка во flash */
            esp_err_t ferr = flash_write_raw(s_hdr_buf, OTA_HEADER_MIN_BYTES, local_err, sizeof(local_err));
            if (ferr != ESP_OK) {
                abort_stream_locked(local_err);
                xSemaphoreGive(s_op_lock);
                set_err_msg(err_buf, err_len, local_err);
                return ferr;
            }
            s_hdr_validated = true;
        }
    }

    /* Шаг 2: записываем оставшуюся часть чанка напрямую во flash */
    if (s_hdr_validated && offset < len) {
        char local_err[96] = {0};
        esp_err_t ferr = flash_write_raw(bytes + offset, len - offset, local_err, sizeof(local_err));
        if (ferr != ESP_OK) {
            abort_stream_locked(local_err);
            xSemaphoreGive(s_op_lock);
            set_err_msg(err_buf, err_len, local_err);
            return ferr;
        }
    }

    /* Обновляем счётчики прогресса */
    bool should_notify = false;
    portENTER_CRITICAL(&s_status_mux);
    s_status.bytes_written += (uint32_t)len;
    if (s_status.total_bytes > 0) {
        uint32_t pct = (uint32_t)(((uint64_t)s_status.bytes_written * 100ULL) / s_status.total_bytes);
        if (pct > 99U) pct = 99U;
        s_status.progress_pct = (uint8_t)pct;
        if (s_status.progress_pct >= s_last_notified_pct + 10U) {
            s_last_notified_pct = s_status.progress_pct;
            should_notify = true;
        }
    }
    portEXIT_CRITICAL(&s_status_mux);

    xSemaphoreGive(s_op_lock);

    if (should_notify) {
        emit_notify();
    }
    return ESP_OK;
}

esp_err_t ota_manager_finish_stream(bool schedule_reboot, char *err_buf, size_t err_len)
{
    if (!s_op_lock || xSemaphoreTake(s_op_lock, pdMS_TO_TICKS(OTA_LOCK_TIMEOUT_MS)) != pdTRUE) {
        set_err_msg(err_buf, err_len, "Таймаут блокировки менеджера OTA");
        return ESP_ERR_TIMEOUT;
    }

    if (!s_stream_open) {
        xSemaphoreGive(s_op_lock);
        set_err_msg(err_buf, err_len, "Сессия OTA не открыта");
        return ESP_ERR_INVALID_STATE;
    }

    if (!s_hdr_validated) {
        abort_stream_locked("Файл слишком мал (< 288 байт)");
        xSemaphoreGive(s_op_lock);
        set_err_msg(err_buf, err_len, "Файл слишком мал (< 288 байт)");
        return ESP_ERR_INVALID_SIZE;
    }

    /* Повторная проверка технологической блокировки перед переключением boot-раздела и рестартом */
    char reason[96] = {0};
    if (!ota_manager_is_allowed(reason, sizeof(reason))) {
        abort_stream_locked(reason);
        xSemaphoreGive(s_op_lock);
        set_err_msg(err_buf, err_len, reason);
        return ESP_ERR_INVALID_STATE;
    }

    portENTER_CRITICAL(&s_status_mux);
    s_status.state = OTA_STATE_VERIFYING;
    portEXIT_CRITICAL(&s_status_mux);

#ifdef ESP_PLATFORM
    esp_err_t err = esp_ota_end(s_ota_handle);
    s_ota_handle = 0;
    if (err != ESP_OK) {
        char msg[96];
        snprintf(msg, sizeof(msg), "Проверка контрольной суммы не пройдена: %s", esp_err_to_name(err));
        abort_stream_locked(msg);
        xSemaphoreGive(s_op_lock);
        set_err_msg(err_buf, err_len, msg);
        return err;
    }

    err = esp_ota_set_boot_partition(s_update_part);
    if (err != ESP_OK) {
        char msg[96];
        snprintf(msg, sizeof(msg), "Ошибка выбора boot-раздела: %s", esp_err_to_name(err));
        abort_stream_locked(msg);
        xSemaphoreGive(s_op_lock);
        set_err_msg(err_buf, err_len, msg);
        return err;
    }
#endif

    s_stream_open = false;

    portENTER_CRITICAL(&s_status_mux);
    s_status.progress_pct = 100;
    s_status.state        = schedule_reboot ? OTA_STATE_REBOOTING : OTA_STATE_IDLE;
    s_status.last_error[0]= '\0';
    portEXIT_CRITICAL(&s_status_mux);

    xSemaphoreGive(s_op_lock);

    ESP_LOGI(TAG, "OTA образ успешно записан и проверен (%lu байт, версия '%s')",
             (unsigned long)s_status.bytes_written, s_status.target_version);
    alarm_raise(ALARM_OTA_SUCCESS, ALARM_CAT_INFO, 0.0f);
    emit_notify();

#ifdef ESP_PLATFORM
    if (schedule_reboot && s_reboot_timer) {
        esp_timer_start_once(s_reboot_timer, OTA_REBOOT_DELAY_US);
    }
#endif

    return ESP_OK;
}

/* --- Фоновое скачивание прошивки по URL (HTTP/HTTPS Pull) --- */

#ifdef ESP_PLATFORM
static void ota_pull_task(void *arg)
{
    (void)arg;
    char err_msg[96] = {0};

    ESP_LOGI(TAG, "Старт фоновой загрузки OTA по URL: %s", s_pull_url);

    esp_http_client_config_t http_cfg = {
        .url               = s_pull_url,
        .timeout_ms        = 15000,
        .buffer_size       = OTA_PULL_CHUNK_SIZE,
        .keep_alive_enable = true,
    };

    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) {
        ota_manager_abort_stream("Ошибка инициализации HTTP-клиента");
        vTaskDelete(NULL);
        return;
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        snprintf(err_msg, sizeof(err_msg), "Не удалось подключиться к серверу OTA: %s",
                 esp_err_to_name(err));
        esp_http_client_cleanup(client);
        ota_manager_abort_stream(err_msg);
        vTaskDelete(NULL);
        return;
    }

    int64_t content_len = esp_http_client_fetch_headers(client);
    int status_code = esp_http_client_get_status_code(client);
    if (status_code != 200) {
        snprintf(err_msg, sizeof(err_msg), "Сервер OTA вернул HTTP %d", status_code);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        ota_manager_abort_stream(err_msg);
        vTaskDelete(NULL);
        return;
    }

    if (content_len > 0) {
        if ((uint64_t)content_len > OTA_MAX_IMAGE_SIZE) {
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            ota_manager_abort_stream("Файл на сервере больше 3 МБ");
            vTaskDelete(NULL);
            return;
        }
        portENTER_CRITICAL(&s_status_mux);
        s_status.total_bytes = (uint32_t)content_len;
        portEXIT_CRITICAL(&s_status_mux);
    }

    uint8_t *buf = malloc(OTA_PULL_CHUNK_SIZE);
    if (!buf) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        ota_manager_abort_stream("Недостаточно RAM для буфера загрузки");
        vTaskDelete(NULL);
        return;
    }

    bool ok = true;
    while (1) {
        int rlen = esp_http_client_read(client, (char *)buf, OTA_PULL_CHUNK_SIZE);
        if (rlen < 0) {
            ota_manager_abort_stream("Обрыв соединения при скачивании прошивки");
            ok = false;
            break;
        }
        if (rlen == 0) {
            if (esp_http_client_is_complete_data_received(client)) {
                break;
            }
            ota_manager_abort_stream("Неполная передача файла прошивки");
            ok = false;
            break;
        }
        if (ota_manager_write_chunk(buf, (size_t)rlen, err_msg, sizeof(err_msg)) != ESP_OK) {
            ok = false;
            break;
        }
    }

    free(buf);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (ok) {
        ota_manager_finish_stream(true, err_msg, sizeof(err_msg));
    }

    vTaskDelete(NULL);
}
#endif

esp_err_t ota_manager_start_pull(const char *url, char *err_buf, size_t err_len)
{
    if (!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)) {
        set_err_msg(err_buf, err_len, "Некорректный URL (ожидается http://... или https://...)");
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(url) >= OTA_URL_MAX_LEN) {
        set_err_msg(err_buf, err_len, "Слишком длинный URL (>= 256 символов)");
        return ESP_ERR_INVALID_ARG;
    }

    if (!s_op_lock || xSemaphoreTake(s_op_lock, pdMS_TO_TICKS(OTA_LOCK_TIMEOUT_MS)) != pdTRUE) {
        set_err_msg(err_buf, err_len, "Таймаут блокировки менеджера OTA");
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t r = begin_stream_internal(OTA_STATE_PULLING, 0, err_buf, err_len);
    if (r != ESP_OK) {
        xSemaphoreGive(s_op_lock);
        return r;
    }

#ifdef ESP_PLATFORM
    snprintf(s_pull_url, sizeof(s_pull_url), "%s", url);
    BaseType_t created = xTaskCreate(ota_pull_task, "ota_pull",
                                     OTA_PULL_TASK_STACK, NULL, OTA_PULL_TASK_PRIO, NULL);
    xSemaphoreGive(s_op_lock);
    if (created != pdPASS) {
        ota_manager_abort_stream("Не удалось создать задачу ota_pull");
        set_err_msg(err_buf, err_len, "Не удалось создать задачу ota_pull");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
#else
    xSemaphoreGive(s_op_lock);
    return ESP_OK;
#endif
}

/* --- Ручной откат на предыдущий раздел --- */

esp_err_t ota_manager_rollback(char *err_buf, size_t err_len)
{
    char reason[96] = {0};
    if (!ota_manager_is_allowed(reason, sizeof(reason))) {
        set_err_msg(err_buf, err_len, reason);
        return ESP_ERR_INVALID_STATE;
    }

#ifdef ESP_PLATFORM
    if (!esp_ota_check_rollback_is_possible()) {
        set_err_msg(err_buf, err_len, "Второй слот OTA не содержит валидной предыдущей прошивки");
        return ESP_ERR_NOT_FOUND;
    }

    portENTER_CRITICAL(&s_status_mux);
    s_status.state = OTA_STATE_REBOOTING;
    portEXIT_CRITICAL(&s_status_mux);
    emit_notify();

    hal_gpio_write_do(0x00);
    ESP_LOGW(TAG, "Запрошен ручной откат прошивки (rollback)...");
    return esp_ota_mark_app_invalid_rollback_and_reboot();
#else
    if (!s_host_rollback_avail) {
        set_err_msg(err_buf, err_len, "Второй слот OTA не содержит валидной предыдущей прошивки");
        return ESP_ERR_NOT_FOUND;
    }
    portENTER_CRITICAL(&s_status_mux);
    s_status.state = OTA_STATE_REBOOTING;
    portEXIT_CRITICAL(&s_status_mux);
    emit_notify();
    return ESP_OK;
#endif
}
