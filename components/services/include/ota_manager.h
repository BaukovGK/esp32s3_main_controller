/**
 * @file ota_manager.h
 * @brief Сервис сетевого обновления прошивки (OTA) с технологическими блокировками
 *
 * Поддерживает:
 *  - Потоковую загрузку прошивки (HTTP Push POST /api/v1/ota/upload)
 *  - Фоновое скачивание по URL (HTTP/HTTPS Pull POST /api/v1/ota/pull и MQTT ro_plant/command/ota)
 *  - Проверку заголовка образа до стирания flash (magic 0xE9, chip_id ESP32-S3, project_name, размер <= 3 МБ)
 *  - Блокировку запуска OTA, если установка не в безопасном состоянии (насосы/ТЭН включены)
 *  - Двухслотовый A/B автооткат загрузчика (10-секундное окно самодиагностики после загрузки новой прошивки)
 */
#pragma once

#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Максимальный размер раздела приложения (ota_0 / ota_1 = 3 МБ в partitions.csv) */
#define OTA_MAX_IMAGE_SIZE       (3U * 1024U * 1024U)

/** Размер первых заголовков образа: esp_image_header_t (24) + segment (8) + esp_app_desc_t (256) */
#define OTA_HEADER_MIN_BYTES     288U

/** Идентификаторы целевых чипов в esp_image_header_t.chip_id */
#define OTA_CHIP_ID_ESP32S3      0x0009U
#define OTA_CHIP_ID_ESP32P4      0x0012U

/** Состояния конечного автомата OTA */
typedef enum {
    OTA_STATE_IDLE = 0,     /* Ожидание, обновление не выполняется */
    OTA_STATE_RECEIVING,    /* Приём потока прошивки (HTTP Push) */
    OTA_STATE_PULLING,      /* Скачивание прошивки по URL (HTTP/MQTT Pull) */
    OTA_STATE_VERIFYING,    /* Проверка контрольной суммы и переключение boot-раздела */
    OTA_STATE_REBOOTING,    /* Образ принят, ожидание отложенной перезагрузки */
    OTA_STATE_ERROR         /* Последняя попытка завершилась ошибкой */
} ota_state_t;

/** Снимок состояния OTA (потокобезопасная копия для REST API, Web UI и MQTT) */
typedef struct {
    ota_state_t state;
    uint8_t     progress_pct;           /* 0..100 */
    uint32_t    bytes_written;
    uint32_t    total_bytes;
    bool        pending_verify;         /* true в первые 10 с после старта новой прошивки */
    bool        rollback_available;     /* есть предыдущий валидный раздел для отката */
    bool        allowed;                /* разрешён ли запуск OTA прямо сейчас (SM_IDLE и DO=0) */
    char        running_version[32];
    char        target_version[32];
    char        running_partition[20];
    char        next_partition[20];
    char        build_date[36];
    char        last_error[96];
} ota_status_t;

/**
 * @brief Callback проверки технологической безопасности перед стартом OTA и перед рестартом.
 *        Должен вернуть true только когда установка остановлена (например, SM_IDLE и DO==0).
 *        При возврате false заполняет reason_buf человекочитаемой причиной отказа.
 */
typedef bool (*ota_safety_check_fn_t)(char *reason_buf, size_t reason_len);

/**
 * @brief Callback уведомления о смене статуса/прогресса OTA (например, для публикации в MQTT).
 */
typedef void (*ota_notify_cb_t)(const ota_status_t *status);

/**
 * @brief Инициализация менеджера OTA.
 *        Определяет активный раздел, версию ПО и при статусе ESP_OTA_IMG_PENDING_VERIFY
 *        запускает 10-секундный таймер подтверждения работоспособности прошивки.
 */
esp_err_t ota_manager_init(void);

/**
 * @brief Зарегистрировать callback проверки технологической безопасности (например, из app_main).
 */
void ota_manager_register_safety_cb(ota_safety_check_fn_t cb);

/**
 * @brief Зарегистрировать callback уведомления о прогрессе/результате OTA (например, MQTT).
 */
void ota_manager_register_notify_cb(ota_notify_cb_t cb);

/**
 * @brief Проверить, разрешён ли запуск OTA в текущий момент.
 */
bool ota_manager_is_allowed(char *reason_buf, size_t reason_len);

/**
 * @brief Получить атомарный снимок статуса OTA.
 */
void ota_manager_get_status(ota_status_t *out);

/**
 * @brief Строковое имя состояния OTA ("idle", "receiving", "pulling", "verifying", "rebooting", "error").
 */
const char *ota_state_str(ota_state_t st);

/**
 * @brief Чистая функция валидации первых 288 байт бинарного образа ESP-IDF.
 *        Проверяет magic (0xE9), chip_id, magic_word дескриптора приложения (0xABCD5432)
 *        и совпадение имени проекта (если expected_project не пуст).
 */
esp_err_t ota_validate_image_header(const uint8_t *hdr, size_t len,
                                    uint16_t expected_chip_id,
                                    const char *expected_project,
                                    char *out_version, size_t ver_len,
                                    char *err_buf, size_t err_len);

/**
 * @brief Начать потоковый приём прошивки.
 * @param total_bytes Ожидаемый размер файла (0 если неизвестен заранее; > OTA_MAX_IMAGE_SIZE отклоняется)
 */
esp_err_t ota_manager_begin_stream(uint32_t total_bytes, char *err_buf, size_t err_len);

/**
 * @brief Записать очередной фрагмент прошивки.
 *        На первых 288 байтах автоматически валидирует заголовок ДО стирания flash.
 */
esp_err_t ota_manager_write_chunk(const void *data, size_t len, char *err_buf, size_t err_len);

/**
 * @brief Завершить запись, проверить контрольную сумму образа, переключить загрузочный раздел
 *        и (при schedule_reboot == true) запланировать безопасную перезагрузку через 1500 мс.
 */
esp_err_t ota_manager_finish_stream(bool schedule_reboot, char *err_buf, size_t err_len);

/**
 * @brief Аварийно прервать текущую потоковую сессию OTA и освободить flash-дескриптор.
 */
void ota_manager_abort_stream(const char *reason);

/**
 * @brief Запустить фоновую задачу скачивания и установки прошивки по HTTP/HTTPS URL.
 *        Поддерживает http://<orange-pi-ip>:8088/<firmware>.bin в локальной сети.
 */
esp_err_t ota_manager_start_pull(const char *url, char *err_buf, size_t err_len);

/**
 * @brief Выполнить ручной откат на предыдущий валидный OTA-слот и перезагрузить контроллер.
 *        Разрешён только в безопасном состоянии установки.
 */
esp_err_t ota_manager_rollback(char *err_buf, size_t err_len);

/**
 * @brief Явно подтвердить валидность текущей прошивки (снимает флаг PENDING_VERIFY).
 */
esp_err_t ota_manager_confirm_boot(void);

#ifdef __cplusplus
}
#endif
