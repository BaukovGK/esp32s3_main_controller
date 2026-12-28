/**
 * @file web_ota.c
 * @brief HTTP REST обработчики OTA-обновления контроллера:
 *        GET  /api/v1/ota/status
 *        POST /api/v1/ota/upload    (application/octet-stream)
 *        POST /api/v1/ota/pull      ({"url": "http://..."})
 *        POST /api/v1/ota/rollback
 */
#include "esp_http_server.h"
#include "esp_log.h"
#include "cJSON.h"

#include "ota_manager.h"
#include "web_auth.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "web_ota";

#define OTA_UPLOAD_BUF_SIZE 4096

static esp_err_t send_json_obj(httpd_req_t *req, const char *status_hdr, cJSON *root)
{
    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json_str) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON format failed");
        return ESP_FAIL;
    }
    if (status_hdr) {
        httpd_resp_set_status(req, status_hdr);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json_str, strlen(json_str));
    free(json_str);
    return ESP_OK;
}

static esp_err_t send_ota_error(httpd_req_t *req, const char *status_hdr, const char *msg)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON alloc failed");
        return ESP_FAIL;
    }
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON_AddStringToObject(root, "error", msg ? msg : "OTA error");
    return send_json_obj(req, status_hdr, root);
}

/* ===== GET /api/v1/ota/status ===== */

static esp_err_t ota_status_get_handler(httpd_req_t *req)
{
    if (!web_auth_check(req)) return ESP_OK;

    ota_status_t st;
    ota_manager_get_status(&st);

    char block_reason[96] = {0};
    if (!st.allowed) {
        ota_manager_is_allowed(block_reason, sizeof(block_reason));
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON alloc failed");
        return ESP_FAIL;
    }

    cJSON_AddStringToObject(root, "state", ota_state_str(st.state));
    cJSON_AddNumberToObject(root, "progress", st.progress_pct);
    cJSON_AddNumberToObject(root, "bytes_written", st.bytes_written);
    cJSON_AddNumberToObject(root, "total_bytes", st.total_bytes);
    cJSON_AddBoolToObject(root, "pending_verify", st.pending_verify);
    cJSON_AddBoolToObject(root, "rollback_available", st.rollback_available);
    cJSON_AddBoolToObject(root, "allowed", st.allowed);
    cJSON_AddStringToObject(root, "version", st.running_version);
    cJSON_AddStringToObject(root, "target_version", st.target_version);
    cJSON_AddStringToObject(root, "partition", st.running_partition);
    cJSON_AddStringToObject(root, "next_partition", st.next_partition);
    cJSON_AddStringToObject(root, "build_date", st.build_date);
    cJSON_AddStringToObject(root, "error", st.last_error);
    cJSON_AddStringToObject(root, "block_reason", block_reason);

    return send_json_obj(req, "200 OK", root);
}

/* ===== POST /api/v1/ota/upload (raw binary firmware) ===== */

static esp_err_t ota_upload_post_handler(httpd_req_t *req)
{
    if (!web_auth_check(req)) return ESP_OK;

    if (req->content_len == 0 || req->content_len > OTA_MAX_IMAGE_SIZE) {
        return send_ota_error(req, "400 Bad Request",
                              "Некорректный размер файла прошивки (ожидается 288 Б .. 3 МБ)");
    }

    char err_msg[96] = {0};
    esp_err_t err = ota_manager_begin_stream((uint32_t)req->content_len, err_msg, sizeof(err_msg));
    if (err != ESP_OK) {
        const char *http_st = (err == ESP_ERR_INVALID_STATE) ? "409 Conflict" : "400 Bad Request";
        return send_ota_error(req, http_st, err_msg);
    }

    char *buf = malloc(OTA_UPLOAD_BUF_SIZE);
    if (!buf) {
        ota_manager_abort_stream("Недостаточно RAM для HTTP-буфера OTA");
        return send_ota_error(req, "500 Internal Server Error", "Out of memory");
    }

    size_t remaining = req->content_len;
    int timeout_retries = 0;

    while (remaining > 0) {
        size_t to_read = (remaining < OTA_UPLOAD_BUF_SIZE) ? remaining : OTA_UPLOAD_BUF_SIZE;
        int received = httpd_req_recv(req, buf, to_read);
        if (received <= 0) {
            if (received == HTTPD_SOCK_ERR_TIMEOUT && ++timeout_retries <= 5) {
                continue;
            }
            free(buf);
            ota_manager_abort_stream("Обрыв соединения при передаче файла прошивки");
            ESP_LOGE(TAG, "Ошибка приёма тела OTA (recv=%d, оставалось=%u)",
                     received, (unsigned)remaining);
            return ESP_FAIL;
        }
        timeout_retries = 0;

        err = ota_manager_write_chunk(buf, (size_t)received, err_msg, sizeof(err_msg));
        if (err != ESP_OK) {
            free(buf);
            /* Закрываем соединение после ответа с причиной ошибки заголовка/записи */
            httpd_resp_set_hdr(req, "Connection", "close");
            return send_ota_error(req, "400 Bad Request", err_msg);
        }
        remaining -= (size_t)received;
    }

    free(buf);

    err = ota_manager_finish_stream(true, err_msg, sizeof(err_msg));
    if (err != ESP_OK) {
        const char *http_st = (err == ESP_ERR_INVALID_STATE) ? "409 Conflict" : "400 Bad Request";
        return send_ota_error(req, http_st, err_msg);
    }

    ota_status_t st;
    ota_manager_get_status(&st);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddStringToObject(root, "version", st.target_version);
    cJSON_AddStringToObject(root, "partition", st.next_partition);
    cJSON_AddNumberToObject(root, "bytes_written", st.bytes_written);
    cJSON_AddNumberToObject(root, "reboot_in_ms", 1500);
    return send_json_obj(req, "200 OK", root);
}

/* ===== POST /api/v1/ota/pull ({"url": "http://..."}) ===== */

static esp_err_t ota_pull_post_handler(httpd_req_t *req)
{
    if (!web_auth_check(req)) return ESP_OK;

    if (req->content_len == 0 || req->content_len >= 512) {
        return send_ota_error(req, "400 Bad Request", "Ожидается JSON {\"url\":\"http://...\"}");
    }

    char body[512];
    int received = httpd_req_recv(req, body, req->content_len);
    if (received <= 0) {
        return send_ota_error(req, "400 Bad Request", "Не удалось прочитать тело запроса");
    }
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (!root) {
        return send_ota_error(req, "400 Bad Request", "Некорректный JSON");
    }

    cJSON *j_url = cJSON_GetObjectItem(root, "url");
    if (!j_url || !cJSON_IsString(j_url) || j_url->valuestring[0] == '\0') {
        cJSON_Delete(root);
        return send_ota_error(req, "400 Bad Request", "Отсутствует строковое поле 'url'");
    }

    char err_msg[96] = {0};
    esp_err_t err = ota_manager_start_pull(j_url->valuestring, err_msg, sizeof(err_msg));
    cJSON_Delete(root);

    if (err != ESP_OK) {
        const char *http_st = (err == ESP_ERR_INVALID_STATE) ? "409 Conflict" : "400 Bad Request";
        return send_ota_error(req, http_st, err_msg);
    }

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "state", "pulling");
    return send_json_obj(req, "200 OK", resp);
}

/* ===== POST /api/v1/ota/rollback ===== */

static esp_err_t ota_rollback_post_handler(httpd_req_t *req)
{
    if (!web_auth_check(req)) return ESP_OK;

    char err_msg[96] = {0};
    esp_err_t err = ota_manager_rollback(err_msg, sizeof(err_msg));
    if (err != ESP_OK) {
        const char *http_st = (err == ESP_ERR_INVALID_STATE) ? "409 Conflict" : "404 Not Found";
        return send_ota_error(req, http_st, err_msg);
    }

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    return send_json_obj(req, "200 OK", resp);
}

/* ===== Регистрация URI ===== */

void web_ota_register(httpd_handle_t server)
{
    static const httpd_uri_t uris[] = {
        {"/api/v1/ota/status",   HTTP_GET,  ota_status_get_handler,   NULL},
        {"/api/v1/ota/upload",   HTTP_POST, ota_upload_post_handler,  NULL},
        {"/api/v1/ota/pull",     HTTP_POST, ota_pull_post_handler,    NULL},
        {"/api/v1/ota/rollback", HTTP_POST, ota_rollback_post_handler, NULL},
    };

    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(server, &uris[i]);
    }
}
