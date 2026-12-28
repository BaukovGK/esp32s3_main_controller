/**
 * @file modbus_poller.c
 * @brief Modbus RTU Master — менеджер циклического опроса
 *
 * Инициализирует esp-modbus v2 master, определяет Data Dictionary для
 * всех опрашиваемых устройств и выполняет циклический опрос по расписанию.
 */
#include "modbus_poller.h"
#include "board_config.h"
#include "alarm_manager.h"
#include "watchdog_task.h"

#include "esp_modbus_master.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <string.h>
#include <math.h>

static const char *TAG = "mb_poller";

/* --- Порог для определения offline (ошибок подряд) --- */
#define DEVICE_OFFLINE_THRESHOLD  10

/* --- Периоды опроса, мс (рассчитаны под 9600 8N2: средняя загрузка шины 43.6%) --- */
#define MB_POLL_PERIOD_AI_MS      200   /* 5 Гц (~48 мс транзакция → 24.0% шины) */
#define MB_POLL_PERIOD_FLOW_MS    1000  /* 1 Гц (~58 мс → 5.8% шины) */
#define MB_POLL_PERIOD_VOL_MS     2000  /* 0.5 Гц (~58 мс → 2.9% шины) */
#define MB_POLL_PERIOD_COND_MS    3000  /* 0.33 Гц (~54 + 47 мс → 3.4% шины) */
#define MB_POLL_PERIOD_KWS_MS     2000  /* 0.5 Гц (50 рег., ~150 мс → 7.5% шины) */

/* --- Modbus function codes (literals — mb_proto.h приватный в esp-modbus v2) --- */
#define MB_FC_READ_HOLDING_REGISTER     0x03
#define MB_FC_READ_INPUT_REGISTER       0x04
#define MB_FC_WRITE_REGISTER            0x06
#define MB_FC_WRITE_MULTIPLE_REGISTERS  0x10

/* --- Прочие таймауты --- */
#define MB_RESPONSE_TIMEOUT_MS    350   /* На 9600 8N2 50 рег. KWS-306L = 105 Б (120.3 мс в линии) + запас отклика */
#define MB_MAX_CID_REGS           CID_KWS_REG_COUNT /* 50 рег. (100 байт) */
#define MB_BUS_INIT_DELAY_MS      500
#define MB_POLL_TASK_INTERVAL_MS  10
#define MB_DATA_LOCK_TIMEOUT_MS   100   /* Phase-1: вместо portMAX_DELAY (writer-side) */
#define MB_GETTER_LOCK_TIMEOUT_MS 50    /* Phase-5 (C-9): короткий таймаут на reader'ах */
#define MB_OFFLINE_BACKOFF_MS     30000 /* Phase-2 (H-9): offline-устройства опрашиваем раз в 30с */

/* --- Макрос для строковых литералов в дескрипторах --- */
#define STR(s) ((char *)(s))

/* --- Контекст esp-modbus master --- */
static void *s_master_ctx = NULL;

/* --- Внутренняя структура записи опроса --- */
typedef struct {
    modbus_cid_t cid;
    uint8_t      slave_addr;
    uint32_t     period_ms;
    int64_t      last_poll_ms;
    size_t       reg_count;     /* количество uint16_t регистров */
    uint16_t    *data_buf;
    uint32_t     error_count;
    bool         first_poll_done; /* Phase-5 (H-modbus-initial-state): true после первого УСПЕШНОГО опроса */
} poll_entry_t;

/* --- Буферы для хранения сырых регистров --- */
static uint16_t s_ai_data[CID_AI_REG_COUNT];
static uint16_t s_flow_data[CID_FLOW_RATE_REG_COUNT];
static uint16_t s_volume_data[CID_FLOW_VOL_REG_COUNT];
static uint16_t s_cond10_data[CID_COND10_REG_COUNT];
static uint16_t s_cond11_data[CID_COND11_REG_COUNT];
static uint16_t s_kws_mains_data[CID_KWS_REG_COUNT];

/* --- Таблица опроса (индекс 0 = высокоприоритетный CID_AI_CHANNELS) --- */
static poll_entry_t s_poll_table[] = {
    { CID_AI_CHANNELS,  MB_ADDR_WAVESHARE_AI, MB_POLL_PERIOD_AI_MS,   0, CID_AI_REG_COUNT,        s_ai_data,        0, false },
    { CID_FLOW_RATES,   MB_ADDR_URZH2KM,      MB_POLL_PERIOD_FLOW_MS, 0, CID_FLOW_RATE_REG_COUNT, s_flow_data,      0, false },
    { CID_FLOW_VOLUMES, MB_ADDR_URZH2KM,      MB_POLL_PERIOD_VOL_MS,  0, CID_FLOW_VOL_REG_COUNT,  s_volume_data,    0, false },
    { CID_COND_ADDR10,  MB_ADDR_SL21_201,     MB_POLL_PERIOD_COND_MS, 0, CID_COND10_REG_COUNT,    s_cond10_data,    0, false },
    { CID_COND_ADDR11,  MB_ADDR_SL21_101,     MB_POLL_PERIOD_COND_MS, 0, CID_COND11_REG_COUNT,    s_cond11_data,    0, false },
    { CID_KWS_MAINS,    MB_ADDR_KWS_MAINS,    MB_POLL_PERIOD_KWS_MS,  0, CID_KWS_REG_COUNT,       s_kws_mains_data, 0, false },
};
#define POLL_TABLE_SIZE (sizeof(s_poll_table) / sizeof(s_poll_table[0]))

/* --- Mutex для защиты данных --- */
static SemaphoreHandle_t s_data_mutex;

/* --- Watchdog handle (получаем при init) --- */
static int s_wdt_handle = -1;

/* Phase-5 (C-9): writer (poll task) использует MB_DATA_LOCK_TIMEOUT_MS,
 * readers (геттеры) — короткий MB_GETTER_LOCK_TIMEOUT_MS, чтобы при
 * зависании одного потока остальные не блокировались надолго. */
static inline bool data_lock_timeout(const char *who, uint32_t timeout_ms, bool raise_alarm)
{
    if (xSemaphoreTake(s_data_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        ESP_LOGE(TAG, "data lock timeout (%s, %lums)", who ? who : "?",
                 (unsigned long)timeout_ms);
        if (raise_alarm) {
            alarm_raise(ALARM_MB_DATA_LOCK_HUNG, ALARM_CAT_ALARM, 0);
        }
        return false;
    }
    return true;
}

static inline bool data_lock(const char *who)
{
    return data_lock_timeout(who, MB_DATA_LOCK_TIMEOUT_MS, true);
}

static inline void data_unlock(void)
{
    xSemaphoreGive(s_data_mutex);
}

/* --- Data Dictionary для esp-modbus v2 --- */
static const mb_parameter_descriptor_t s_device_params[] = {
    /* CID_AI_CHANNELS: Waveshare AI, slave 1, input regs 0x0000, 8 regs */
    {
        .cid            = CID_AI_CHANNELS,
        .param_key      = "AI_ch",
        .param_units    = "raw",
        .mb_slave_addr  = MB_ADDR_WAVESHARE_AI,
        .mb_param_type  = MB_PARAM_INPUT,
        .mb_reg_start   = 0x0000,
        .mb_size        = CID_AI_REG_COUNT,
        .param_offset   = 0,
        .param_type     = PARAM_TYPE_ASCII,
        .param_size     = CID_AI_REG_COUNT * 2,
        .param_opts     = { .opt1 = 0, .opt2 = 0, .opt3 = 0 },
        .access         = PAR_PERMS_READ
    },
    /* CID_FLOW_RATES: УРЖ2КМ расход, slave 2, holding regs 0x0000, 8 regs */
    {
        .cid            = CID_FLOW_RATES,
        .param_key      = "Flow",
        .param_units    = "raw",
        .mb_slave_addr  = MB_ADDR_URZH2KM,
        .mb_param_type  = MB_PARAM_HOLDING,
        .mb_reg_start   = 0x0000,
        .mb_size        = CID_FLOW_RATE_REG_COUNT,
        .param_offset   = 0,
        .param_type     = PARAM_TYPE_ASCII,
        .param_size     = CID_FLOW_RATE_REG_COUNT * 2,
        .param_opts     = { .opt1 = 0, .opt2 = 0, .opt3 = 0 },
        .access         = PAR_PERMS_READ
    },
    /* CID_FLOW_VOLUMES: УРЖ2КМ объём, slave 2, holding regs 0x0036, 8 regs (4 float-WS) */
    {
        .cid            = CID_FLOW_VOLUMES,
        .param_key      = "Vol",
        .param_units    = "raw",
        .mb_slave_addr  = MB_ADDR_URZH2KM,
        .mb_param_type  = MB_PARAM_HOLDING,
        .mb_reg_start   = 0x0036,
        .mb_size        = CID_FLOW_VOL_REG_COUNT,
        .param_offset   = 0,
        .param_type     = PARAM_TYPE_ASCII,
        .param_size     = CID_FLOW_VOL_REG_COUNT * 2,
        .param_opts     = { .opt1 = 0, .opt2 = 0, .opt3 = 0 },
        .access         = PAR_PERMS_READ
    },
    /* CID_COND_ADDR10: СЛ21-201-100Т addr 10, holding regs 0x0000..0x0005 (6 regs: X1_LO, X1_HI, t1, X2_LO, X2_HI, t2) */
    {
        .cid            = CID_COND_ADDR10,
        .param_key      = "Cond10",
        .param_units    = "raw",
        .mb_slave_addr  = MB_ADDR_SL21_201,
        .mb_param_type  = MB_PARAM_HOLDING,
        .mb_reg_start   = 0x0000,
        .mb_size        = CID_COND10_REG_COUNT,
        .param_offset   = 0,
        .param_type     = PARAM_TYPE_ASCII,
        .param_size     = CID_COND10_REG_COUNT * 2,
        .param_opts     = { .opt1 = 0, .opt2 = 0, .opt3 = 0 },
        .access         = PAR_PERMS_READ
    },
    /* CID_COND_ADDR11: СЛ21-101-100Т addr 11, holding regs 0x0000..0x0002 (3 regs: X1_LO, X1_HI, t1).
     * 1-канальный прибор: чтение >3 регистров вызывает Modbus Exception 0x02 (Illegal Data Address). */
    {
        .cid            = CID_COND_ADDR11,
        .param_key      = "Cond11",
        .param_units    = "raw",
        .mb_slave_addr  = MB_ADDR_SL21_101,
        .mb_param_type  = MB_PARAM_HOLDING,
        .mb_reg_start   = 0x0000,
        .mb_size        = CID_COND11_REG_COUNT,
        .param_offset   = 0,
        .param_type     = PARAM_TYPE_ASCII,
        .param_size     = CID_COND11_REG_COUNT * 2,
        .param_opts     = { .opt1 = 0, .opt2 = 0, .opt3 = 0 },
        .access         = PAR_PERMS_READ
    },
    /* CID_KWS_MAINS: KWS-306L slave 20 (вводной 3-фазный счётчик), holding regs 0x000E..0x003F (50 regs) */
    {
        .cid            = CID_KWS_MAINS,
        .param_key      = "KWS_Mains",
        .param_units    = "raw",
        .mb_slave_addr  = MB_ADDR_KWS_MAINS,
        .mb_param_type  = MB_PARAM_HOLDING,
        .mb_reg_start   = 0x000E,
        .mb_size        = CID_KWS_REG_COUNT,
        .param_offset   = 0,
        .param_type     = PARAM_TYPE_ASCII,
        .param_size     = CID_KWS_REG_COUNT * 2,
        .param_opts     = { .opt1 = 0, .opt2 = 0, .opt3 = 0 },
        .access         = PAR_PERMS_READ
    },
    /* --- Health-check (mb_device_check) --- */
    /* CID_AI_MODES: Waveshare AI, holding 0x1000..0x1007, RW (one-time setup
     * для перевода каналов в режим 4–20mA). В s_poll_table[] не входит —
     * читается/пишется напрямую через mbc_master_send_request. */
    {
        .cid            = CID_AI_MODES,
        .param_key      = "AI_modes",
        .param_units    = "raw",
        .mb_slave_addr  = MB_ADDR_WAVESHARE_AI,
        .mb_param_type  = MB_PARAM_HOLDING,
        .mb_reg_start   = 0x1000,
        .mb_size        = CID_AI_MODES_COUNT,
        .param_offset   = 0,
        .param_type     = PARAM_TYPE_ASCII,
        .param_size     = CID_AI_MODES_COUNT * 2,
        .param_opts     = { .opt1 = 0, .opt2 = 0, .opt3 = 0 },
        .access         = PAR_PERMS_READ_WRITE
    },
    /* CID_AI_VERSION: Waveshare AI, holding 0x8000, R-only — FW version */
    {
        .cid            = CID_AI_VERSION,
        .param_key      = "AI_ver",
        .param_units    = "raw",
        .mb_slave_addr  = MB_ADDR_WAVESHARE_AI,
        .mb_param_type  = MB_PARAM_HOLDING,
        .mb_reg_start   = 0x8000,
        .mb_size        = CID_AI_VERSION_COUNT,
        .param_offset   = 0,
        .param_type     = PARAM_TYPE_ASCII,
        .param_size     = CID_AI_VERSION_COUNT * 2,
        .param_opts     = { .opt1 = 0, .opt2 = 0, .opt3 = 0 },
        .access         = PAR_PERMS_READ
    },
    /* CID_AI_DEV_ADDR: Waveshare AI, holding 0x4000, R-only — slave address */
    {
        .cid            = CID_AI_DEV_ADDR,
        .param_key      = "AI_addr",
        .param_units    = "raw",
        .mb_slave_addr  = MB_ADDR_WAVESHARE_AI,
        .mb_param_type  = MB_PARAM_HOLDING,
        .mb_reg_start   = 0x4000,
        .mb_size        = CID_AI_DEV_ADDR_COUNT,
        .param_offset   = 0,
        .param_type     = PARAM_TYPE_ASCII,
        .param_size     = CID_AI_DEV_ADDR_COUNT * 2,
        .param_opts     = { .opt1 = 0, .opt2 = 0, .opt3 = 0 },
        .access         = PAR_PERMS_READ
    },
};
#define NUM_DEVICE_PARAMS (sizeof(s_device_params) / sizeof(s_device_params[0]))

esp_err_t modbus_poller_init(void)
{
    s_data_mutex = xSemaphoreCreateMutex();
    if (s_data_mutex == NULL) {
        ESP_LOGE(TAG, "Не удалось создать mutex");
        return ESP_ERR_NO_MEM;
    }

    /* 1. Создание esp-modbus v2 serial master */
    mb_communication_info_t comm = {
        .ser_opts = {
            .mode             = MB_RTU,
            .port             = BOARD_RS485_UART_PORT,
            .uid              = 0,
            .response_tout_ms = MB_RESPONSE_TIMEOUT_MS,
            .baudrate         = BOARD_RS485_BAUDRATE,
            .data_bits        = UART_DATA_8_BITS,
            .stop_bits        = UART_STOP_BITS_2,
            .parity           = UART_PARITY_DISABLE,
        }
    };

    esp_err_t err = mbc_master_create_serial(&comm, &s_master_ctx);
    if (err != ESP_OK || s_master_ctx == NULL) {
        ESP_LOGE(TAG, "mbc_master_create_serial ошибка: %s", esp_err_to_name(err));
        return err;
    }

    /* 2. Назначение GPIO для UART (после create, до start) */
    err = uart_set_pin(BOARD_RS485_UART_PORT,
                       BOARD_RS485_TX_GPIO,
                       BOARD_RS485_RX_GPIO,
                       BOARD_RS485_RTS_GPIO,
                       UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_set_pin ошибка: %s", esp_err_to_name(err));
        return err;
    }

    /* 3. Регистрация Data Dictionary */
    err = mbc_master_set_descriptor(s_master_ctx, s_device_params, NUM_DEVICE_PARAMS);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mbc_master_set_descriptor ошибка: %s", esp_err_to_name(err));
        return err;
    }

    /* 4. RS-485 полудуплекс */
    err = uart_set_mode(BOARD_RS485_UART_PORT, UART_MODE_RS485_HALF_DUPLEX);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_set_mode ошибка: %s", esp_err_to_name(err));
        return err;
    }

    /* 5. Старт стека */
    err = mbc_master_start(s_master_ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mbc_master_start ошибка: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "Modbus master инициализирован: %d CID, UART%d %d бод 8N2",
             (int)NUM_DEVICE_PARAMS, BOARD_RS485_UART_PORT, BOARD_RS485_BAUDRATE);
    return ESP_OK;
}

/* Вспомогательная функция опроса одной записи таблицы */
static bool poll_single_entry(poll_entry_t *entry, int64_t now_ms)
{
    uint32_t period = entry->period_ms;
    if (entry->error_count >= DEVICE_OFFLINE_THRESHOLD) {
        period = MB_OFFLINE_BACKOFF_MS;
    }
    if (entry->first_poll_done && (now_ms - entry->last_poll_ms) < (int64_t)period) {
        return false;
    }
    if (!entry->first_poll_done && entry->last_poll_ms != 0 &&
        (now_ms - entry->last_poll_ms) < (int64_t)period) {
        return false;
    }

    uint8_t temp_buf[MB_MAX_CID_REGS * 2];
    uint8_t param_type = 0;

    esp_err_t err = mbc_master_get_parameter(
        s_master_ctx, entry->cid, temp_buf, &param_type);

    if (data_lock("poll")) {
        if (err == ESP_OK) {
            for (size_t r = 0; r < entry->reg_count; r++) {
                entry->data_buf[r] = (uint16_t)(temp_buf[r * 2] << 8) |
                                      temp_buf[r * 2 + 1];
            }
            if (entry->error_count > 0) {
                ESP_LOGI(TAG, "Slave %d CID %d: связь восстановлена",
                         entry->slave_addr, entry->cid);
            }
            entry->error_count = 0;
            if (!entry->first_poll_done) {
                entry->first_poll_done = true;
                ESP_LOGI(TAG, "Slave %d CID %d: первый успешный опрос",
                         entry->slave_addr, entry->cid);
            }
        } else {
            entry->error_count++;
            if (entry->error_count == 1 ||
                entry->error_count == DEVICE_OFFLINE_THRESHOLD) {
                ESP_LOGW(TAG, "Slave %d CID %d: ошибка %s (cnt=%lu)",
                         entry->slave_addr, entry->cid,
                         esp_err_to_name(err),
                         (unsigned long)entry->error_count);
            }
        }
        data_unlock();
    }

    entry->last_poll_ms = esp_timer_get_time() / 1000;
    return true;
}

void modbus_poller_task(void *arg)
{
    /* Получаем handle watchdog'а из аргумента (encoding `+1`,
     * см. WDT_HANDLE_TO_ARG в watchdog_task.h). */
    s_wdt_handle = WDT_ARG_TO_HANDLE(arg);

    ESP_LOGI(TAG, "Задача опроса запущена (wdt_handle=%d, 9600 8N2)", s_wdt_handle);

    /* Начальная задержка для стабилизации шины */
    vTaskDelay(pdMS_TO_TICKS(MB_BUS_INIT_DELAY_MS));

    /* Индекс циклического чередования «медленных» запросов (1..POLL_TABLE_SIZE-1).
     * На 9600 8N2 мы всегда сначала проверяем s_poll_table[0] (Waveshare AI, P1..P4, T),
     * а затем выполняем НЕ БОЛЕЕ ОДНОГО созревшего медленного CID за итерацию.
     * Это исключает 415-мс пачку запросов на кратных секундах и гарантирует
     * реакцию защит по давлению не хуже ~200 мс. */
    size_t slow_rr = 1;

    while (1) {
        if (!modbus_poller_is_paused()) {
            int64_t now = esp_timer_get_time() / 1000;  /* мс */

            /* 1. Высокий приоритет: аналоговые датчики давления и температуры */
            (void)poll_single_entry(&s_poll_table[0], now);

            /* 2. Не более одного созревшего медленного запроса между проверками AI */
            now = esp_timer_get_time() / 1000;
            if (POLL_TABLE_SIZE > 1) {
                size_t slow_cnt = POLL_TABLE_SIZE - 1;
                for (size_t step = 0; step < slow_cnt; step++) {
                    size_t idx = 1 + ((slow_rr - 1 + step) % slow_cnt);
                    if (poll_single_entry(&s_poll_table[idx], now)) {
                        slow_rr = 1 + (idx % slow_cnt);
                        break;
                    }
                }
            }
        }

        /* Кормим watchdog (Phase-1: K-5) даже во время сервисной паузы ПНЛ */
        if (s_wdt_handle >= 0) {
            watchdog_feed_h(s_wdt_handle);
        }

        vTaskDelay(pdMS_TO_TICKS(MB_POLL_TASK_INTERVAL_MS));
    }
}

/* --- Потокобезопасные getter-функции --- */

/* Phase-5 (C-9, C-10, H-modbus-initial-state):
 *   - Пред-обнуление out в самом начале: caller никогда не получает мусор
 *     даже на ошибочных путях.
 *   - Короткий таймаут лока (MB_GETTER_LOCK_TIMEOUT_MS = 50мс): readers
 *     не висят при зависании poll task'а.
 *   - Проверка first_poll_done: пока не было первого УСПЕШНОГО ответа,
 *     возвращаем ESP_ERR_INVALID_STATE — caller не должен трактовать
 *     нули как валидные данные.
 *   - На таймаут лока — ESP_ERR_TIMEOUT.
 *   - На неизвестный CID — ESP_ERR_NOT_FOUND.
 */

/* Найти запись опроса по CID. Не требует лока — таблица read-only. */
static poll_entry_t *find_entry_by_cid(modbus_cid_t cid)
{
    for (size_t i = 0; i < POLL_TABLE_SIZE; i++) {
        if (s_poll_table[i].cid == cid) {
            return &s_poll_table[i];
        }
    }
    return NULL;
}

static esp_err_t get_raw_data_by_cid(modbus_cid_t cid, uint16_t *out, size_t out_count)
{
    poll_entry_t *entry = find_entry_by_cid(cid);
    if (entry == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    if (out == NULL || out_count < entry->reg_count) {
        return ESP_ERR_INVALID_SIZE;
    }

    /* C-10: out зануляется ДО любых проверок состояния — на любом
     * ошибочном выходе caller получит чистый буфер, а не стек. */
    memset(out, 0, out_count * sizeof(uint16_t));

    if (!data_lock_timeout("get_raw", MB_GETTER_LOCK_TIMEOUT_MS, false)) {
        return ESP_ERR_TIMEOUT;
    }

    /* H-modbus-initial-state: до первого успешного опроса данных нет. */
    if (!entry->first_poll_done) {
        data_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    memcpy(out, entry->data_buf, entry->reg_count * sizeof(uint16_t));
    data_unlock();
    return ESP_OK;
}

esp_err_t modbus_poller_get_ai_raw(uint16_t *out, size_t count)
{
    return get_raw_data_by_cid(CID_AI_CHANNELS, out, count);
}

esp_err_t modbus_poller_get_flow_raw(uint16_t *out, size_t count)
{
    return get_raw_data_by_cid(CID_FLOW_RATES, out, count);
}

esp_err_t modbus_poller_get_volume_raw(uint16_t *out, size_t count)
{
    return get_raw_data_by_cid(CID_FLOW_VOLUMES, out, count);
}

esp_err_t modbus_poller_get_cond10_raw(uint16_t *out, size_t count)
{
    return get_raw_data_by_cid(CID_COND_ADDR10, out, count);
}

esp_err_t modbus_poller_get_cond11_raw(uint16_t *out, size_t count)
{
    return get_raw_data_by_cid(CID_COND_ADDR11, out, count);
}

esp_err_t modbus_poller_get_kws_mains_raw(uint16_t *out, size_t count)
{
    return get_raw_data_by_cid(CID_KWS_MAINS, out, count);
}

/* --- Статус устройств --- */

bool modbus_poller_is_device_online(uint8_t slave_addr)
{
    /* C-9/C-10: операции под локом, на таймаут — false (не online).
     * H-modbus-initial-state: устройство, по которому ещё не было ни
     * одного успешного опроса, считается offline — иначе caller примет
     * стартовые нули за «всё в порядке».
     *
     * Логика: устройство online <=> найдено в таблице И существует
     * хотя бы одна запись с first_poll_done==true И max(error_count)
     * по записям с first_poll_done < THRESHOLD. */
    if (!data_lock_timeout("is_online", MB_GETTER_LOCK_TIMEOUT_MS, false)) {
        return false;
    }
    bool any_polled = false;
    uint32_t max_errors = 0;
    bool found = false;
    for (size_t i = 0; i < POLL_TABLE_SIZE; i++) {
        if (s_poll_table[i].slave_addr == slave_addr) {
            found = true;
            if (s_poll_table[i].first_poll_done) {
                any_polled = true;
                if (s_poll_table[i].error_count > max_errors) {
                    max_errors = s_poll_table[i].error_count;
                }
            }
        }
    }
    data_unlock();
    if (!found || !any_polled) {
        return false;
    }
    return max_errors < DEVICE_OFFLINE_THRESHOLD;
}

uint32_t modbus_poller_get_error_count(uint8_t slave_addr)
{
    /* C-9: чтение под локом. На таймаут / отсутствие устройства /
     * до первого опроса — возвращаем 0 (нет данных об ошибках). */
    if (!data_lock_timeout("get_errors", MB_GETTER_LOCK_TIMEOUT_MS, false)) {
        return 0;
    }
    uint32_t max_errors = 0;
    for (size_t i = 0; i < POLL_TABLE_SIZE; i++) {
        if (s_poll_table[i].slave_addr == slave_addr &&
            s_poll_table[i].first_poll_done) {
            if (s_poll_table[i].error_count > max_errors) {
                max_errors = s_poll_table[i].error_count;
            }
        }
    }
    data_unlock();
    return max_errors;
}

size_t modbus_poller_get_slave_addrs(uint8_t *out, size_t max_cnt)
{
    if (out == NULL || max_cnt == 0) return 0;
    /* C-10: занулить буфер до любых ошибочных выходов. */
    memset(out, 0, max_cnt * sizeof(uint8_t));

    /* Таблица s_poll_table[].slave_addr задана статически и неизменна
     * после init — лок не нужен. Но для единообразия с C-9 берём короткий
     * лок: на таймаут возвращаем 0 устройств. */
    if (!data_lock_timeout("get_addrs", MB_GETTER_LOCK_TIMEOUT_MS, false)) {
        return 0;
    }
    size_t n = 0;
    for (size_t i = 0; i < POLL_TABLE_SIZE && n < max_cnt; i++) {
        uint8_t a = s_poll_table[i].slave_addr;
        /* Дедупликация: один slave может опрашиваться несколькими CID */
        bool dup = false;
        for (size_t k = 0; k < n; k++) {
            if (out[k] == a) { dup = true; break; }
        }
        if (!dup) out[n++] = a;
    }
    data_unlock();
    return n;
}

/* --- Однократные holding read/write через esp-modbus low-level API ---
 *
 * Для health-check'а нам нужно ходить в регистры устройства, не входящие в
 * циклический опрос (FW version, channel modes, device addr). esp-modbus v2
 * предоставляет mbc_master_send_request() — синхронный запрос с
 * сериализацией доступа к шине внутри стека, поэтому брать s_data_mutex не
 * требуется. Регистры передаются массивом uint16_t в host-endian, библиотека
 * сама делает byte-swap при формировании PDU. */

static volatile bool s_poller_paused = false;

void modbus_poller_set_paused(bool paused)
{
    s_poller_paused = paused;
}

bool modbus_poller_is_paused(void)
{
    return s_poller_paused;
}

void modbus_poller_reset_device_stats(void)
{
    if (!data_lock_timeout("reset_stats", 200, true)) {
        return;
    }
    for (size_t i = 0; i < POLL_TABLE_SIZE; i++) {
        s_poll_table[i].error_count = 0;
        s_poll_table[i].last_poll_ms = 0;
    }
    data_unlock();
}

esp_err_t modbus_poller_read_input(uint8_t slave, uint16_t addr,
                                   uint16_t *out, size_t count)
{
    if (out == NULL || count == 0 || count > 125) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_master_ctx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    mb_param_request_t req = {
        .slave_addr = slave,
        .command    = MB_FC_READ_INPUT_REGISTER,
        .reg_start  = addr,
        .reg_size   = (uint16_t)count,
    };
    return mbc_master_send_request(s_master_ctx, &req, out);
}

esp_err_t modbus_poller_read_holding(uint8_t slave, uint16_t addr,
                                     uint16_t *out, size_t count)
{
    if (out == NULL || count == 0 || count > 125) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_master_ctx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    mb_param_request_t req = {
        .slave_addr = slave,
        .command    = MB_FC_READ_HOLDING_REGISTER,
        .reg_start  = addr,
        .reg_size   = (uint16_t)count,
    };
    esp_err_t err = mbc_master_send_request(s_master_ctx, &req, out);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "read_holding slave=%d addr=0x%04X cnt=%u: %s",
                 slave, addr, (unsigned)count, esp_err_to_name(err));
    }
    return err;
}

esp_err_t modbus_poller_write_holding(uint8_t slave, uint16_t addr,
                                      const uint16_t *data, size_t count)
{
    if (data == NULL || count == 0 || count > 123) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_master_ctx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    /* Phase: при count==1 используем FC 0x06 — он короче в эфире и не
     * требует префикса byte-count. Остальные счётчики идут через 0x10. */
    mb_param_request_t req = {
        .slave_addr = slave,
        .command    = (count == 1) ? MB_FC_WRITE_REGISTER
                                   : MB_FC_WRITE_MULTIPLE_REGISTERS,
        .reg_start  = addr,
        .reg_size   = (uint16_t)count,
    };
    /* esp-modbus принимает не-const void*; const-cast безопасен — функция
     * только читает буфер для FC 0x06/0x10. */
    esp_err_t err = mbc_master_send_request(s_master_ctx, &req, (void *)data);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "write_holding slave=%d addr=0x%04X cnt=%u: %s",
                 slave, addr, (unsigned)count, esp_err_to_name(err));
    }
    return err;
}
