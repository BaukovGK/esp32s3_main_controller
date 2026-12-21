#!/usr/bin/env bash
# =============================================================================
# Автоматическое развёртывание серверного стека RO_system на Orange Pi 5
# (Eclipse Mosquitto 2.0 + InfluxDB 2.7 + Telegraf 1.32 + Nginx OTA + mDNS)
#
# Запуск на Orange Pi 5:
#   chmod +x scripts/bootstrap_orangepi.sh scripts/provision_devices.sh
#   ./scripts/bootstrap_orangepi.sh
#
# Флаги:
#   --force-regen   Перегенерировать пароли MQTT и файл mosquitto/config/passwd
#   --skip-avahi    Не настраивать имя хоста ro-server / службу avahi-daemon
# =============================================================================
set -euo pipefail

FORCE_REGEN=0
SKIP_AVAHI=0
for arg in "$@"; do
    case "$arg" in
        --force-regen) FORCE_REGEN=1 ;;
        --skip-avahi)  SKIP_AVAHI=1 ;;
        -h|--help)
            sed -n '2,14p' "$0"
            exit 0
            ;;
        *)
            echo "Неизвестный параметр: $arg" >&2
            exit 1
            ;;
    esac
done

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRV_ROOT="${RO_SRV_ROOT:-/srv/ro_system}"
STACK_DIR="${SRV_ROOT}/stack"
CREDS_ENV="${SRV_ROOT}/CREDENTIALS.env"
CREDS_TXT="${SRV_ROOT}/CREDENTIALS.txt"

SUDO=""
if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
    SUDO="sudo"
fi

echo "====================================================================="
echo " [RO_system] Автонастройка сервера телеметрии и MQTT на Orange Pi 5"
echo "====================================================================="

# 1. Проверка зависимостей
for bin in docker openssl awk; do
    if ! command -v "$bin" >/dev/null 2>&1; then
        echo "[ОШИБКА] Не найдена утилита '$bin'. Установите Docker Engine и openssl (см. README.md, разд. 4)." >&2
        exit 1
    fi
done

# 2. Создание структуры каталогов на NVMe SSD и проверка носителя
echo "[1/7] Подготовка каталогов данных в ${SRV_ROOT}..."
$SUDO mkdir -p \
    "${STACK_DIR}" \
    "${SRV_ROOT}/mosquitto/data" \
    "${SRV_ROOT}/mosquitto/log" \
    "${SRV_ROOT}/influxdb/data" \
    "${SRV_ROOT}/influxdb/config" \
    "${SRV_ROOT}/ota" \
    "${SRV_ROOT}/backups"

if command -v findmnt >/dev/null 2>&1; then
    MNT_SRC="$(findmnt -no SOURCE -T "${SRV_ROOT}" 2>/dev/null || true)"
    if [[ "${MNT_SRC}" == *mmcblk* ]]; then
        echo "[ВНИМАНИЕ] ${SRV_ROOT} сейчас расположен на microSD (${MNT_SRC})!"
        echo "           Для длительной эксплуатации перенесите /srv/ro_system на M.2 NVMe SSD."
    else
        echo "  Носитель данных ${SRV_ROOT}: ${MNT_SRC:-OK}"
    fi
fi

# Копируем файлы стека в /srv/ro_system/stack, если скрипт запущен из клона репозитория
if [[ "${SRC_DIR}" != "${STACK_DIR}" ]]; then
    echo "  Синхронизация файлов стека из ${SRC_DIR} -> ${STACK_DIR}..."
    $SUDO cp -a "${SRC_DIR}/." "${STACK_DIR}/"
fi

TARGET_USER="${SUDO_USER:-$(id -un)}"
$SUDO chown -R "${TARGET_USER}:${TARGET_USER}" "${STACK_DIR}" "${SRV_ROOT}/ota"
$SUDO chmod +x "${STACK_DIR}/scripts/"*.sh

# Права для контейнера eclipse-mosquitto:2.0 (фиксированный UID:GID = 1883:1883)
$SUDO chown -R 1883:1883 "${SRV_ROOT}/mosquitto"
$SUDO chmod 750 "${SRV_ROOT}/mosquitto/data" "${SRV_ROOT}/mosquitto/log"

# 3. Настройка mDNS (ro-server.local)
if [[ "${SKIP_AVAHI}" -eq 0 ]]; then
    echo "[2/7] Настройка сетевого имени mDNS (ro-server.local)..."
    if command -v hostnamectl >/dev/null 2>&1; then
        CUR_HOST="$(hostnamectl --static 2>/dev/null || hostname)"
        if [[ "${CUR_HOST}" != "ro-server" ]]; then
            $SUDO hostnamectl set-hostname ro-server || true
        fi
    fi
    if ! command -v avahi-daemon >/dev/null 2>&1 && command -v apt-get >/dev/null 2>&1; then
        $SUDO apt-get update -qq && $SUDO apt-get install -y -qq avahi-daemon || true
    fi
    if command -v systemctl >/dev/null 2>&1; then
        $SUDO systemctl enable --now avahi-daemon >/dev/null 2>&1 || true
    fi
else
    echo "[2/7] Настройка mDNS пропущена (--skip-avahi)."
fi

# 4. Генерация (или загрузка существующих) паролей и токенов
echo "[3/7] Подготовка учётных данных и секретов..."
gen_pass() {
    openssl rand -base64 24 | tr -dc 'A-Za-z0-9' | head -c 20
}

if [[ -f "${CREDS_ENV}" && "${FORCE_REGEN}" -eq 0 ]]; then
    echo "  Найден существующий ${CREDS_ENV} — переиспользуем сохранённые пароли."
    # shellcheck disable=SC1090
    $SUDO test -r "${CREDS_ENV}" && eval "$($SUDO cat "${CREDS_ENV}")"
else
    MQTT_PLC_USER="ro_plant"
    MQTT_PLC_PASSWORD="$(gen_pass)"
    MQTT_HMI_USER="ro_hmi"
    MQTT_HMI_PASSWORD="$(gen_pass)"
    MQTT_TELEGRAF_USER="telegraf"
    MQTT_TELEGRAF_PASSWORD="$(gen_pass)"
    MQTT_HA_USER="homeassistant"
    MQTT_HA_PASSWORD="$(gen_pass)"

    INFLUXDB_ADMIN_USER="ro_admin"
    INFLUXDB_ADMIN_PASSWORD="$(gen_pass)"
    INFLUXDB_ORG="ro_plant_org"
    INFLUXDB_BUCKET_RAW="ro_telemetry_raw"
    INFLUXDB_RETENTION_RAW="90d"
    INFLUXDB_ADMIN_TOKEN="$(openssl rand -hex 32)"
    INFLUXDB_TELEGRAF_TOKEN="${INFLUXDB_ADMIN_TOKEN}"
    INFLUXDB_ANALYST_TOKEN=""
fi

write_stack_env() {
    cat > "${STACK_DIR}/.env" <<EOF
INFLUXDB_ADMIN_USER=${INFLUXDB_ADMIN_USER}
INFLUXDB_ADMIN_PASSWORD=${INFLUXDB_ADMIN_PASSWORD}
INFLUXDB_ORG=${INFLUXDB_ORG}
INFLUXDB_BUCKET_RAW=${INFLUXDB_BUCKET_RAW}
INFLUXDB_RETENTION_RAW=${INFLUXDB_RETENTION_RAW}
INFLUXDB_ADMIN_TOKEN=${INFLUXDB_ADMIN_TOKEN}
INFLUXDB_TELEGRAF_TOKEN=${INFLUXDB_TELEGRAF_TOKEN}
MQTT_TELEGRAF_USER=${MQTT_TELEGRAF_USER}
MQTT_TELEGRAF_PASSWORD=${MQTT_TELEGRAF_PASSWORD}
EOF
    chmod 600 "${STACK_DIR}/.env"
}

write_stack_env

# 5. Генерация хешей паролей Mosquitto 2.0 (PBKDF2-SHA512)
echo "[4/7] Формирование файла паролей Mosquitto (mosquitto/config/passwd)..."
$SUDO chown "${TARGET_USER}:${TARGET_USER}" "${STACK_DIR}/mosquitto/config"
rm -f "${STACK_DIR}/mosquitto/config/passwd"

docker run --rm -v "${STACK_DIR}/mosquitto/config:/mosquitto/config" eclipse-mosquitto:2.0 \
    sh -c "mosquitto_passwd -c -b /mosquitto/config/passwd '${MQTT_PLC_USER}' '${MQTT_PLC_PASSWORD}' && \
           mosquitto_passwd -b /mosquitto/config/passwd '${MQTT_HMI_USER}' '${MQTT_HMI_PASSWORD}' && \
           mosquitto_passwd -b /mosquitto/config/passwd '${MQTT_TELEGRAF_USER}' '${MQTT_TELEGRAF_PASSWORD}' && \
           mosquitto_passwd -b /mosquitto/config/passwd '${MQTT_HA_USER}' '${MQTT_HA_PASSWORD}'"

$SUDO chown 1883:1883 "${STACK_DIR}/mosquitto/config/passwd" "${STACK_DIR}/mosquitto/config/acl.conf"
$SUDO chmod 0600 "${STACK_DIR}/mosquitto/config/passwd" "${STACK_DIR}/mosquitto/config/acl.conf"

# 6. Запуск контейнеров и ожидание готовности InfluxDB 2.7
echo "[5/7] Запуск контейнеров Docker Compose..."
cd "${STACK_DIR}"
docker compose up -d

echo -n "  Ожидание готовности InfluxDB (ro_influxdb)..."
for _ in $(seq 1 45); do
    HC="$(docker inspect -f '{{if .State.Health}}{{.State.Health.Status}}{{else}}starting{{end}}' ro_influxdb 2>/dev/null || echo starting)"
    if [[ "${HC}" == "healthy" ]]; then
        echo " OK (healthy)"
        break
    fi
    echo -n "."
    sleep 2
done

HC_FINAL="$(docker inspect -f '{{if .State.Health}}{{.State.Health.Status}}{{else}}unknown{{end}}' ro_influxdb 2>/dev/null || echo unknown)"
if [[ "${HC_FINAL}" != "healthy" ]]; then
    echo ""
    echo "[ОШИБКА] Контейнер ro_influxdb не вышел в статус healthy (статус: ${HC_FINAL}). Проверьте: docker logs ro_influxdb" >&2
    exit 1
fi

# 7. Идемпотентная настройка бакета ro_telemetry_1h, раздельных токенов и Flux-задачи
echo "[6/7] Настройка архивного бакета, write-only токена Telegraf и почасовой задачи Flux..."

ARCH_ID="$(docker exec ro_influxdb influx bucket list \
    --name ro_telemetry_1h --org "${INFLUXDB_ORG}" --token "${INFLUXDB_ADMIN_TOKEN}" \
    --hide-headers 2>/dev/null | awk 'NR==1{print $1}' || true)"

if [[ -z "${ARCH_ID}" ]]; then
    docker exec ro_influxdb influx bucket create \
        --name ro_telemetry_1h \
        --org "${INFLUXDB_ORG}" \
        --retention 0 \
        --token "${INFLUXDB_ADMIN_TOKEN}" >/dev/null
    ARCH_ID="$(docker exec ro_influxdb influx bucket list \
        --name ro_telemetry_1h --org "${INFLUXDB_ORG}" --token "${INFLUXDB_ADMIN_TOKEN}" \
        --hide-headers | awk 'NR==1{print $1}')"
    echo "  Создан бессрочный бакет ro_telemetry_1h (ID=${ARCH_ID})."
else
    echo "  Бакет ro_telemetry_1h уже существует (ID=${ARCH_ID})."
fi

RAW_ID="$(docker exec ro_influxdb influx bucket list \
    --name "${INFLUXDB_BUCKET_RAW}" --org "${INFLUXDB_ORG}" --token "${INFLUXDB_ADMIN_TOKEN}" \
    --hide-headers | awk 'NR==1{print $1}')"

if [[ "${INFLUXDB_TELEGRAF_TOKEN}" == "${INFLUXDB_ADMIN_TOKEN}" ]]; then
    NEW_TG_TOKEN="$(docker exec ro_influxdb influx auth create \
        --org "${INFLUXDB_ORG}" \
        --write-bucket "${RAW_ID}" \
        --description "telegraf_write_only_ro_raw" \
        --token "${INFLUXDB_ADMIN_TOKEN}" \
        --hide-headers | awk 'NR==1{print $3}')"
    if [[ -n "${NEW_TG_TOKEN}" ]]; then
        INFLUXDB_TELEGRAF_TOKEN="${NEW_TG_TOKEN}"
        write_stack_env
        docker compose up -d telegraf
        echo "  Выпущен и применён ограниченный write-only токен для Telegraf."
    fi
fi

if [[ -z "${INFLUXDB_ANALYST_TOKEN:-}" ]]; then
    INFLUXDB_ANALYST_TOKEN="$(docker exec ro_influxdb influx auth create \
        --org "${INFLUXDB_ORG}" \
        --read-bucket "${RAW_ID}" \
        --read-bucket "${ARCH_ID}" \
        --description "analyst_read_only_ro_buckets" \
        --token "${INFLUXDB_ADMIN_TOKEN}" \
        --hide-headers | awk 'NR==1{print $3}' || true)"
fi

EXISTING_TASK="$(docker exec ro_influxdb influx task list \
    --org "${INFLUXDB_ORG}" --token "${INFLUXDB_ADMIN_TOKEN}" \
    --hide-headers 2>/dev/null | grep -F "ro_downsample_1h" || true)"

if [[ -z "${EXISTING_TASK}" ]]; then
    docker exec -i ro_influxdb influx task create \
        --org "${INFLUXDB_ORG}" \
        --token "${INFLUXDB_ADMIN_TOKEN}" - < "${STACK_DIR}/influxdb/downsample_1h.flux" >/dev/null
    echo "  Зарегистрирована почасовая задача агрегации downsample_1h.flux."
else
    echo "  Задача ro_downsample_1h уже активна."
fi

# Ежедневный cron-бэкап в 03:15
if [[ -d /etc/cron.d ]]; then
    echo "15 3 * * * root ${STACK_DIR}/scripts/backup_ro_storage.sh >> /var/log/ro_backup.log 2>&1" \
        | $SUDO tee /etc/cron.d/ro_system_backup >/dev/null
    $SUDO chmod 644 /etc/cron.d/ro_system_backup
fi

# 8. Сохранение карточки доступов для скрипта автопривязки плат и инженера ПНЛ
echo "[7/7] Сохранение карточки доступов..."
SERVER_IP="$(hostname -I 2>/dev/null | awk '{print $1}')"
SERVER_IP="${SERVER_IP:-192.168.88.10}"

$SUDO tee "${CREDS_ENV}" >/dev/null <<EOF
SERVER_IP='${SERVER_IP}'
MQTT_BROKER_URI='mqtt://${SERVER_IP}:1883'
MQTT_BROKER_MDNS_URI='mqtt://ro-server.local:1883'
OTA_BASE_URL='http://${SERVER_IP}:8088'
MQTT_PLC_USER='${MQTT_PLC_USER}'
MQTT_PLC_PASSWORD='${MQTT_PLC_PASSWORD}'
MQTT_HMI_USER='${MQTT_HMI_USER}'
MQTT_HMI_PASSWORD='${MQTT_HMI_PASSWORD}'
MQTT_TELEGRAF_USER='${MQTT_TELEGRAF_USER}'
MQTT_TELEGRAF_PASSWORD='${MQTT_TELEGRAF_PASSWORD}'
MQTT_HA_USER='${MQTT_HA_USER}'
MQTT_HA_PASSWORD='${MQTT_HA_PASSWORD}'
INFLUXDB_ADMIN_USER='${INFLUXDB_ADMIN_USER}'
INFLUXDB_ADMIN_PASSWORD='${INFLUXDB_ADMIN_PASSWORD}'
INFLUXDB_ORG='${INFLUXDB_ORG}'
INFLUXDB_BUCKET_RAW='${INFLUXDB_BUCKET_RAW}'
INFLUXDB_ADMIN_TOKEN='${INFLUXDB_ADMIN_TOKEN}'
INFLUXDB_TELEGRAF_TOKEN='${INFLUXDB_TELEGRAF_TOKEN}'
INFLUXDB_ANALYST_TOKEN='${INFLUXDB_ANALYST_TOKEN}'
EOF
$SUDO chmod 600 "${CREDS_ENV}"

$SUDO tee "${CREDS_TXT}" >/dev/null <<EOF
=====================================================================
 КАРТОЧКА ДОСТУПОВ СЕРВЕРА RO_SYSTEM (Orange Pi 5)
 Сформировано: $(date -Is)
=====================================================================

Сетевые адреса узлов:
  Сервер Orange Pi 5 : ${SERVER_IP}  (mDNS: ro-server.local)
  MQTT Mosquitto     : mqtt://${SERVER_IP}:1883  (mqtt://ro-server.local:1883)
  InfluxDB 2.7 UI    : http://${SERVER_IP}:8086  (http://ro-server.local:8086)
  Сервер прошивок OTA: http://${SERVER_IP}:8088  (/srv/ro_system/ota/)
  ПЛК ESP32-S3       : http://ro-plant.local/    (резерв DHCP: 192.168.88.20)
  Экран ESP32-P4 HMI : http://ro-hmi.local/      (резерв DHCP: 192.168.88.21)

Учётные записи MQTT (Mosquitto ACL):
  1) ПЛК ESP32-S3    : ${MQTT_PLC_USER} / ${MQTT_PLC_PASSWORD}
  2) Панель HMI      : ${MQTT_HMI_USER} / ${MQTT_HMI_PASSWORD}
  3) Telegraf (RO)   : ${MQTT_TELEGRAF_USER} / ${MQTT_TELEGRAF_PASSWORD}
  4) Home Assistant  : ${MQTT_HA_USER} / ${MQTT_HA_PASSWORD}

InfluxDB 2.7 (Организация: ${INFLUXDB_ORG}):
  Web UI логин/пароль: ${INFLUXDB_ADMIN_USER} / ${INFLUXDB_ADMIN_PASSWORD}
  Бакеты             : ${INFLUXDB_BUCKET_RAW} (90 сут), ro_telemetry_1h (бессрочно)
  Read-Only токен CSV: ${INFLUXDB_ANALYST_TOKEN}
  Admin токен        : ${INFLUXDB_ADMIN_TOKEN}

Автоматическая привязка ПЛК и экрана HMI по сети (без перепрошивки):
  ${STACK_DIR}/scripts/provision_devices.sh
=====================================================================
EOF
$SUDO chmod 600 "${CREDS_TXT}"

echo ""
echo "ГОТОВО! Все сервисы запущены, доступы сохранены в ${CREDS_TXT}."
echo "Следующий шаг — автоматическая привязка ПЛК и экрана HMI:"
echo "  ${STACK_DIR}/scripts/provision_devices.sh"
