#!/usr/bin/env bash
# =============================================================================
# Автоматическая сетевая привязка ПЛК (ESP32-S3) и панели оператора (ESP32-P4)
# к MQTT-брокеру и серверу OTA на Orange Pi 5 (запись в NVS без перепрошивки).
#
# Запуск на Orange Pi 5 (автоматически читает /srv/ro_system/CREDENTIALS.env):
#   ./scripts/provision_devices.sh
#
# Запуск с ноутбука инженера:
#   ./scripts/provision_devices.sh \
#     --broker mqtt://192.168.88.10:1883 \
#     --plc-pass '<пароль ro_plant>' \
#     --hmi-pass '<пароль ro_hmi>'
#
# Дополнительные параметры:
#   --use-mdns               Записать mqtt://ro-server.local:1883 вместо IP
#   --plc-host <host|ip>     Явный адрес ПЛК (по умолчанию: ro-plant.local -> 192.168.88.20)
#   --hmi-host <host|ip>     Явный адрес HMI (по умолчанию: ro-hmi.local   -> 192.168.88.21)
#   --basic-auth <user:pass> Логин:пароль HTTP Basic Auth (если включён на платах)
# =============================================================================
set -euo pipefail

CREDS_ENV="${RO_CREDS_ENV:-/srv/ro_system/CREDENTIALS.env}"
USE_MDNS=0
BROKER_URI=""
OTA_BASE=""
PLC_HOST=""
HMI_HOST=""
PLC_USER="ro_plant"
PLC_PASS=""
HMI_USER="ro_hmi"
HMI_PASS=""
BASIC_AUTH=""

if [[ -f "${CREDS_ENV}" ]]; then
    if [[ -r "${CREDS_ENV}" ]]; then
        # shellcheck disable=SC1090
        source "${CREDS_ENV}"
    elif command -v sudo >/dev/null 2>&1; then
        eval "$(sudo cat "${CREDS_ENV}")"
    fi
    BROKER_URI="${MQTT_BROKER_URI:-}"
    OTA_BASE="${OTA_BASE_URL:-}"
    PLC_USER="${MQTT_PLC_USER:-ro_plant}"
    PLC_PASS="${MQTT_PLC_PASSWORD:-}"
    HMI_USER="${MQTT_HMI_USER:-ro_hmi}"
    HMI_PASS="${MQTT_HMI_PASSWORD:-}"
fi

while [[ $# -gt 0 ]]; do
    case "$1" in
        --use-mdns)   USE_MDNS=1; shift ;;
        --broker)     BROKER_URI="$2"; shift 2 ;;
        --ota-base)   OTA_BASE="$2"; shift 2 ;;
        --plc-host)   PLC_HOST="$2"; shift 2 ;;
        --hmi-host)   HMI_HOST="$2"; shift 2 ;;
        --plc-pass)   PLC_PASS="$2"; shift 2 ;;
        --hmi-pass)   HMI_PASS="$2"; shift 2 ;;
        --basic-auth) BASIC_AUTH="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,20p' "$0"
            exit 0
            ;;
        *)
            echo "Неизвестный аргумент: $1" >&2
            exit 1
            ;;
    esac
done

if [[ "${USE_MDNS}" -eq 1 ]]; then
    BROKER_URI="mqtt://ro-server.local:1883"
    OTA_BASE="${OTA_BASE:-http://ro-server.local:8088}"
fi

BROKER_URI="${BROKER_URI:-mqtt://192.168.88.10:1883}"
OTA_BASE="${OTA_BASE:-http://192.168.88.10:8088}"

if [[ -z "${PLC_PASS}" || -z "${HMI_PASS}" ]]; then
    echo "[ОШИБКА] Не заданы пароли MQTT (--plc-pass / --hmi-pass) и не найден ${CREDS_ENV}." >&2
    exit 1
fi

CURL_AUTH=()
if [[ -n "${BASIC_AUTH}" ]]; then
    CURL_AUTH=(-u "${BASIC_AUTH}")
fi

resolve_target() {
    local explicit="$1"
    local mdns_name="$2"
    local fallback_ip="$3"
    local probe_path="$4"

    if [[ -n "${explicit}" ]]; then
        echo "${explicit}"
        return 0
    fi
    if curl -fsS --connect-timeout 2 "${CURL_AUTH[@]}" "http://${mdns_name}${probe_path}" >/dev/null 2>&1; then
        echo "${mdns_name}"
        return 0
    fi
    if curl -fsS --connect-timeout 2 "${CURL_AUTH[@]}" "http://${fallback_ip}${probe_path}" >/dev/null 2>&1; then
        echo "${fallback_ip}"
        return 0
    fi
    echo ""
}

echo "====================================================================="
echo " [RO_system] Автопривязка ПЛК и экрана HMI к брокеру ${BROKER_URI}"
echo "====================================================================="

STATUS_EXIT=0

# 1. Привязка основного контроллера ESP32-S3
TARGET_PLC="$(resolve_target "${PLC_HOST}" "ro-plant.local" "192.168.88.20" "/api/v1/ota/status")"
if [[ -z "${TARGET_PLC}" ]]; then
    echo "[ПЛК ESP32-S3] НЕ НАЙДЕН по http://ro-plant.local/ и http://192.168.88.20/"
    echo "               Проверьте питание 24В (FU1, FU6 MyPads) и кабель Ethernet ПЛК."
    STATUS_EXIT=1
else
    echo "[ПЛК ESP32-S3] Обнаружен по адресу http://${TARGET_PLC}/ — запись конфигурации MQTT в NVS..."
    PLC_JSON=$(printf '{"broker_uri":"%s","username":"%s","password":"%s","client_id":"ro_plant","publish_interval_s":5,"enabled":1}' \
        "${BROKER_URI}" "${PLC_USER}" "${PLC_PASS}")
    curl -fsS --connect-timeout 4 "${CURL_AUTH[@]}" \
        -X POST "http://${TARGET_PLC}/api/v1/config/mqtt" \
        -H "Content-Type: application/json" \
        -d "${PLC_JSON}" >/dev/null
    sleep 2
    PLC_ST="$(curl -fsS --connect-timeout 3 "${CURL_AUTH[@]}" "http://${TARGET_PLC}/api/v1/mqtt/status" || echo '{}')"
    echo "  Ответ ПЛК: ${PLC_ST}"
fi

echo ""

# 2. Привязка сенсорной панели оператора ESP32-P4 HMI
TARGET_HMI="$(resolve_target "${HMI_HOST}" "ro-hmi.local" "192.168.88.21" "/api/v1/ota/status")"
if [[ -z "${TARGET_HMI}" ]]; then
    echo "[Экран ESP32-P4 HMI] НЕ НАЙДЕН по http://ro-hmi.local/ и http://192.168.88.21/"
    echo "                     Проверьте питание 24В двери (FU2 -> DC-DC 5В) и патч-корд Порт 3 MyPads."
    STATUS_EXIT=1
else
    echo "[Экран ESP32-P4 HMI] Обнаружен по адресу http://${TARGET_HMI}/ — запись конфигурации MQTT/OTA в NVS..."
    HMI_JSON=$(printf '{"broker_uri":"%s","username":"%s","password":"%s","hmi_ota_url":"%s/ro_hmi.bin","plc_ota_url":"%s/basic.bin"}' \
        "${BROKER_URI}" "${HMI_USER}" "${HMI_PASS}" "${OTA_BASE}" "${OTA_BASE}")
    curl -fsS --connect-timeout 4 "${CURL_AUTH[@]}" \
        -X POST "http://${TARGET_HMI}/api/v1/config/mqtt" \
        -H "Content-Type: application/json" \
        -d "${HMI_JSON}" >/dev/null
    sleep 2
    HMI_ST="$(curl -fsS --connect-timeout 3 "${CURL_AUTH[@]}" "http://${TARGET_HMI}/api/v1/config/mqtt" || echo '{}')"
    echo "  Ответ HMI: ${HMI_ST}"
fi

echo ""
if [[ "${STATUS_EXIT}" -eq 0 ]]; then
    echo "УСПЕШНО: ПЛК и экран HMI привязаны к брокеру!"
    echo "Откройте Мастер пусконаладки RS-485 и I/O: http://${TARGET_PLC}/"
else
    echo "ЗАВЕРШЕНО С ПРЕДУПРЕЖДЕНИЯМИ: часть устройств была не в сети (повторите запуск после подачи питания)."
fi
exit "${STATUS_EXIT}"
