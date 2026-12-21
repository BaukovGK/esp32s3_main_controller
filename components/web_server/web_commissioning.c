/**
 * @file web_commissioning.c
 * @brief Сервисные REST-эндпоинты Мастера быстрого подключения и пусконаладки (ПНЛ):
 *        - POST /api/v1/commissioning/rs485/scan  — сканер шины RS-485 (9600 8N2)
 *        - POST /api/v1/commissioning/kws/assign  — 1-клик смена адреса KWS-306L (1 -> 20)
 *        - POST /api/v1/commissioning/verify      — автонастройка AI (4–20 мА) + проверка 5 устр.
 *        - POST /api/v1/commissioning/pulse_do    — импульсный тест RO1..RO5 + замер отклика DI6..DI8
 */
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_config.h"
#include "hal_gpio.h"
#include "modbus_poller.h"
#include "mb_device_check.h"
#include "state_machine.h"
#include "web_auth.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "web_comm";

#define COMM_MAX_BODY_LEN       256
#define COMM_BUS_SETTLE_MS      250
#define COMM_EEPROM_COMMIT_MS   300

static esp_err_t send_comm_json(httpd_req_t *req, cJSON *root)
{
    char *str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!str) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON alloc failed");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, str, strlen(str));
    free(str);
    return ESP_OK;
}

static esp_err_t send_comm_err(httpd_req_t *req, const char *http_status, const char *msg)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, msg);
        return ESP_FAIL;
    }
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON_AddStringToObject(root, "error", msg ? msg : "error");
    httpd_resp_set_status(req, http_status);
    return send_comm_json(req, root);
}

static bool is_plant_stopped_for_bus_service(void)
{
    sm_state_t st = state_machine_get_state();
    return (st == SM_IDLE || st == SM_FAULT) && (hal_gpio_read_do_state() == 0x00);
}

static cJSON *parse_optional_json(httpd_req_t *req, bool *out_err)
{
    *out_err = false;
    if (req->content_len <= 0) {
        return NULL;
    }
    if (req->content_len > COMM_MAX_BODY_LEN) {
        *out_err = true;
        return NULL;
    }
    char buf[COMM_MAX_BODY_LEN + 1];
    int r = httpd_req_recv(req, buf, req->content_len);
    if (r <= 0) {
        *out_err = true;
        return NULL;
    }
    buf[r] = '\0';
    cJSON *j = cJSON_Parse(buf);
    if (!j) {
        *out_err = true;
    }
    return j;
}

/* ===== 1. POST /api/v1/commissioning/rs485/scan ===== */

static esp_err_t rs485_scan_post_handler(httpd_req_t *req)
{
    if (!web_auth_check(req)) return ESP_OK;
    if (!is_plant_stopped_for_bus_service()) {
        return send_comm_err(req, "409 Conflict",
                             "Сканирование RS-485 разрешено только при остановленной установке (IDLE / DO=0)");
    }

    static const struct {
        uint8_t     addr;
        const char *role;
    } probe_list[] = {
        {  1, "Slave 1 (Waveshare AI 8CH / заводской адрес)" },
        {  2, "Slave 2 (УРЖ2КМ — расходомер 4 кан.)" },
        {  5, "Slave 5 (заводской адрес СЛ21 — требует смены!)" },
        { 10, "Slave 10 (СЛ21-201-100Т — σ1 FEED, σ2 PERM1)" },
        { 11, "Slave 11 (СЛ21-101-100Т — σ3 PERM2)" },
        { 20, "Slave 20 (KWS-306L — вводной 3ф счётчик)" },
    };

    modbus_poller_set_paused(true);
    vTaskDelay(pdMS_TO_TICKS(COMM_BUS_SETTLE_MS));

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON *arr = cJSON_AddArrayToObject(root, "devices");

    for (size_t i = 0; i < sizeof(probe_list) / sizeof(probe_list[0]); i++) {
        uint8_t addr = probe_list[i].addr;
        uint16_t regs[6] = {0};
        bool online = false;
        bool warning = false;
        char detected[128] = "Не отвечает";
        char hint[160] = "";

        if (addr == 1) {
            uint16_t ai_ver = 0;
            uint16_t kws_cfg = 0;
            bool has_ai  = (modbus_poller_read_holding(1, 0x8000, &ai_ver, 1) == ESP_OK);
            bool has_kws = (modbus_poller_read_holding(1, 0x000C, &kws_cfg, 1) == ESP_OK);
            if (has_ai && !has_kws) {
                online = true;
                snprintf(detected, sizeof(detected),
                         "Waveshare AI 8CH (FW V%u.%02u)",
                         (unsigned)(ai_ver / 100), (unsigned)(ai_ver % 100));
                snprintf(hint, sizeof(hint), "Готов к работе на Slave 1");
            } else if (has_kws && !has_ai) {
                online = true;
                warning = true;
                snprintf(detected, sizeof(detected),
                         "Новый счётчик KWS-306L на заводском адресе 1 (0x000C=0x%04X)",
                         (unsigned)kws_cfg);
                snprintf(hint, sizeof(hint),
                         "Нажмите «Привязать KWS-306L (1 -> 20)», затем подключите Waveshare AI");
            } else if (has_ai && has_kws) {
                online = true;
                warning = true;
                snprintf(detected, sizeof(detected), "Конфликт двух устройств на адресе 1!");
                snprintf(hint, sizeof(hint),
                         "Временно отключите A+ у Waveshare AI и переведите KWS-306L на адрес 20");
            } else {
                snprintf(hint, sizeof(hint),
                         "Проверьте питание 24В (FU3) и полярность A+/B- (или возможна коллизия на адресе 1)");
            }
        } else if (addr == 2) {
            if (modbus_poller_read_holding(2, 0x0000, regs, 2) == ESP_OK) {
                online = true;
                snprintf(detected, sizeof(detected), "УРЖ2КМ отвечает (9600 RTU)");
                snprintf(hint, sizeof(hint), "Готов (Slave 2)");
            } else {
                snprintf(hint, sizeof(hint),
                         "Проверьте ~230В (QF3), разъём Х7 (1=A+, 3=B-) и подрежимы 03=2, 04=9.6, 05=002");
            }
        } else if (addr == 5) {
            if (modbus_poller_read_holding(5, 0x0000, regs, 3) == ESP_OK) {
                online = true;
                warning = true;
                snprintf(detected, sizeof(detected), "Обнаружен СЛ21 на заводском адресе 005!");
                snprintf(hint, sizeof(hint),
                         "В меню СЛ21 «МВ интерфейс» смените адрес на 010 (2-кан.) или 011 (1-кан.) и сохраните");
            } else {
                snprintf(detected, sizeof(detected), "Свободно (заводских приборов на адр. 5 нет)");
                snprintf(hint, sizeof(hint), "Норма");
            }
        } else if (addr == 10) {
            if (modbus_poller_read_holding(10, 0x0000, regs, 6) == ESP_OK) {
                online = true;
                uint32_t raw1 = ((uint32_t)regs[1] << 16) | regs[0];
                uint32_t raw2 = ((uint32_t)regs[4] << 16) | regs[3];
                snprintf(detected, sizeof(detected),
                         "СЛ21-201-100Т (σ1=%.1f, σ2=%.1f мкСм/см)",
                         (double)raw1 / 100.0, (double)raw2 / 100.0);
                snprintf(hint, sizeof(hint), "Готов (Slave 10, 9600 8N2)");
            } else {
                snprintf(hint, sizeof(hint),
                         "В меню СЛ21-201 выставите: Адрес=010, Скорость=9600, Паритет=стоп-бит2 -> СОХРАНИТЬ");
            }
        } else if (addr == 11) {
            if (modbus_poller_read_holding(11, 0x0000, regs, 3) == ESP_OK) {
                online = true;
                uint32_t raw1 = ((uint32_t)regs[1] << 16) | regs[0];
                snprintf(detected, sizeof(detected),
                         "СЛ21-101-100Т (σ3=%.2f мкСм/см)", (double)raw1 / 100.0);
                snprintf(hint, sizeof(hint), "Готов (Slave 11, 9600 8N2)");
            } else {
                snprintf(hint, sizeof(hint),
                         "В меню СЛ21-101 выставите: Адрес=011, Скорость=9600, Паритет=стоп-бит2 -> СОХРАНИТЬ");
            }
        } else if (addr == 20) {
            if (modbus_poller_read_holding(20, 0x000E, regs, 3) == ESP_OK) {
                online = true;
                snprintf(detected, sizeof(detected),
                         "KWS-306L 3ф (Ua=%.1fВ, Ub=%.1fВ, Uc=%.1fВ)",
                         (double)regs[0] / 100.0, (double)regs[1] / 100.0, (double)regs[2] / 100.0);
                snprintf(hint, sizeof(hint), "Готов (Slave 20)");
            } else {
                snprintf(hint, sizeof(hint),
                         "Если счётчик новый (адрес 1) — привяжите кнопкой ниже или в меню прибора п.14 -> 20");
            }
        }

        cJSON *item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "addr", addr);
        cJSON_AddStringToObject(item, "role", probe_list[i].role);
        cJSON_AddBoolToObject(item, "online", online);
        cJSON_AddBoolToObject(item, "warning", warning);
        cJSON_AddStringToObject(item, "detected", detected);
        cJSON_AddStringToObject(item, "hint", hint);
        cJSON_AddItemToArray(arr, item);
    }

    modbus_poller_set_paused(false);
    ESP_LOGI(TAG, "RS-485 scan завершён");
    return send_comm_json(req, root);
}

/* ===== 2. POST /api/v1/commissioning/kws/assign ===== */

static esp_err_t kws_assign_post_handler(httpd_req_t *req)
{
    if (!web_auth_check(req)) return ESP_OK;
    if (!is_plant_stopped_for_bus_service()) {
        return send_comm_err(req, "409 Conflict",
                             "Смена адреса KWS-306L разрешена только в режиме IDLE (DO=0)");
    }

    bool parse_err = false;
    cJSON *body = parse_optional_json(req, &parse_err);
    if (parse_err) {
        return send_comm_err(req, "400 Bad Request", "Некорректный JSON");
    }

    int from_addr = 1;
    int to_addr   = MB_ADDR_KWS_MAINS; /* 20 */
    if (body) {
        cJSON *jf = cJSON_GetObjectItem(body, "from_addr");
        cJSON *jt = cJSON_GetObjectItem(body, "to_addr");
        if (jf && cJSON_IsNumber(jf)) from_addr = jf->valueint;
        if (jt && cJSON_IsNumber(jt)) to_addr   = jt->valueint;
        cJSON_Delete(body);
    }
    if (from_addr < 1 || from_addr > 247 || to_addr < 1 || to_addr > 247 || from_addr == to_addr) {
        return send_comm_err(req, "400 Bad Request", "Недопустимые адреса Modbus (1..247)");
    }

    modbus_poller_set_paused(true);
    vTaskDelay(pdMS_TO_TICKS(COMM_BUS_SETTLE_MS));

    /* Защита от случайной записи в модуль Waveshare AI 8CH на адресе 1 */
    if (from_addr == MB_ADDR_WAVESHARE_AI) {
        uint16_t ai_ver = 0;
        if (modbus_poller_read_holding(1, 0x8000, &ai_ver, 1) == ESP_OK) {
            modbus_poller_set_paused(false);
            return send_comm_err(req, "409 Conflict",
                                 "На адресе 1 отвечает Waveshare AI 8CH! Временно отсоедините провод A+ от Waveshare AI перед привязкой нового KWS-306L.");
        }
    }

    uint16_t cur_cfg = 0;
    if (modbus_poller_read_holding((uint8_t)from_addr, 0x000C, &cur_cfg, 1) != ESP_OK) {
        modbus_poller_set_paused(false);
        return send_comm_err(req, "409 Conflict",
                             "Счётчик KWS-306L не ответил по исходному адресу (проверьте питание L1/N и A/B)");
    }

    /* Регистр 0x000C KWS-306L: HI = 0x02 (9600 бод), LO = новый Slave ID */
    uint16_t new_cfg = (uint16_t)((0x02u << 8) | ((uint8_t)to_addr));
    esp_err_t werr = modbus_poller_write_holding((uint8_t)from_addr, 0x000C, &new_cfg, 1);
    vTaskDelay(pdMS_TO_TICKS(COMM_EEPROM_COMMIT_MS));

    uint16_t u_regs[3] = {0};
    esp_err_t verr = modbus_poller_read_holding((uint8_t)to_addr, 0x000E, u_regs, 3);
    modbus_poller_reset_device_stats();
    modbus_poller_set_paused(false);

    if (werr != ESP_OK && verr != ESP_OK) {
        return send_comm_err(req, "409 Conflict", "Ошибка записи регистра 0x000C в KWS-306L");
    }

    ESP_LOGI(TAG, "KWS-306L переведён с адреса %d на %d (verified=%d)",
             from_addr, to_addr, (verr == ESP_OK));

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddNumberToObject(resp, "from_addr", from_addr);
    cJSON_AddNumberToObject(resp, "to_addr", to_addr);
    cJSON_AddBoolToObject(resp, "verified", verr == ESP_OK);
    if (verr == ESP_OK) {
        cJSON_AddNumberToObject(resp, "ua", (double)u_regs[0] / 100.0);
        cJSON_AddNumberToObject(resp, "ub", (double)u_regs[1] / 100.0);
        cJSON_AddNumberToObject(resp, "uc", (double)u_regs[2] / 100.0);
    }
    return send_comm_json(req, resp);
}

/* ===== 3. POST /api/v1/commissioning/verify ===== */

static esp_err_t verify_devices_post_handler(httpd_req_t *req)
{
    if (!web_auth_check(req)) return ESP_OK;
    if (!is_plant_stopped_for_bus_service()) {
        return send_comm_err(req, "409 Conflict",
                             "Автонастройка и проверка приборов разрешены только в режиме IDLE (DO=0)");
    }

    modbus_poller_reset_device_stats();
    esp_err_t chk = mb_device_check_run();

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddBoolToObject(resp, "all_passed", chk == ESP_OK);
    cJSON_AddStringToObject(resp, "message",
                            (chk == ESP_OK)
                            ? "Все 5 приборов RS-485 прошли проверку, каналы Waveshare AI в режиме 4–20 мА"
                            : "Часть приборов RS-485 не ответила или вне диапазона — запустите сканер шины");
    return send_comm_json(req, resp);
}

/* ===== 4. POST /api/v1/commissioning/pulse_do ===== */

static esp_err_t pulse_do_post_handler(httpd_req_t *req)
{
    if (!web_auth_check(req)) return ESP_OK;

    if (state_machine_get_state() != SM_MANUAL) {
        return send_comm_err(req, "409 Conflict",
                             "Импульсный тест реле разрешён только в режиме РУЧНОЙ (MANUAL)");
    }
    if (hal_gpio_is_estop_raw()) {
        return send_comm_err(req, "409 Conflict",
                             "Активен АВАРИЙНЫЙ СТОП (DI5 разомкнут) — проверьте грибок E-STOP / перемычку XT4:5");
    }

    bool parse_err = false;
    cJSON *body = parse_optional_json(req, &parse_err);
    if (parse_err || !body) {
        if (body) cJSON_Delete(body);
        return send_comm_err(req, "400 Bad Request", "Укажите JSON {\"channel\": 1..5}");
    }

    int ch = 0;
    int duration_ms = 1200;
    cJSON *jc = cJSON_GetObjectItem(body, "channel");
    cJSON *jd = cJSON_GetObjectItem(body, "duration_ms");
    if (jc && cJSON_IsNumber(jc)) ch = jc->valueint;
    if (jd && cJSON_IsNumber(jd)) duration_ms = jd->valueint;
    cJSON_Delete(body);

    if (ch < 1 || ch > 5) {
        return send_comm_err(req, "400 Bad Request", "Допустимые релейные каналы: 1..5 (RO1..RO5)");
    }
    if (duration_ms < 200)  duration_ms = 200;
    if (duration_ms > 3000) duration_ms = 3000;

    int fb_di = 0;
    if (ch == BOARD_DO_PUMP_FEED)        fb_di = BOARD_DI_PUMP1_CONFIRM; /* DI6 */
    else if (ch == BOARD_DO_PUMP_STAGE1) fb_di = BOARD_DI_PUMP2_CONFIRM; /* DI7 */
    else if (ch == BOARD_DO_PUMP_STAGE2) fb_di = BOARD_DI_PUMP3_CONFIRM; /* DI8 */

    uint8_t pulse_mask = (uint8_t)(1u << (ch - 1));
    int64_t t_start_us = esp_timer_get_time();
    int latency_ms = -1;
    bool confirmed = (fb_di == 0);

    state_machine_manual_set_do(pulse_mask);

    int elapsed_ms = 0;
    while (elapsed_ms < duration_ms) {
        if (hal_gpio_is_estop_raw() || state_machine_get_state() != SM_MANUAL) {
            break;
        }
        if (fb_di > 0 && latency_ms < 0) {
            uint8_t di = hal_gpio_read_di();
            if (di & (1u << (fb_di - 1))) {
                latency_ms = (int)((esp_timer_get_time() - t_start_us) / 1000LL);
                confirmed = true;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        elapsed_ms += 10;
    }

    /* Гарантированное отключение реле после тестового импульса */
    state_machine_manual_set_do(0x00);

    ESP_LOGI(TAG, "Импульсный тест RO%d (%d мс): fb_di=%d confirmed=%d latency=%d мс",
             ch, duration_ms, fb_di, (int)confirmed, latency_ms);

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddNumberToObject(resp, "channel", ch);
    cJSON_AddNumberToObject(resp, "feedback_di", fb_di);
    cJSON_AddBoolToObject(resp, "confirmed", confirmed);
    cJSON_AddNumberToObject(resp, "latency_ms", latency_ms);
    return send_comm_json(req, resp);
}

void web_commissioning_register(httpd_handle_t server)
{
    static const httpd_uri_t uris[] = {
        { "/api/v1/commissioning/rs485/scan", HTTP_POST, rs485_scan_post_handler,     NULL },
        { "/api/v1/commissioning/kws/assign", HTTP_POST, kws_assign_post_handler,     NULL },
        { "/api/v1/commissioning/verify",     HTTP_POST, verify_devices_post_handler, NULL },
        { "/api/v1/commissioning/pulse_do",   HTTP_POST, pulse_do_post_handler,       NULL },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(server, &uris[i]);
    }
}
