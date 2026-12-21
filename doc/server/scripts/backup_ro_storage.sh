#!/usr/bin/env bash
# =============================================================================
# Ежедневное резервное копирование InfluxDB 2.x и retained-базы Mosquitto
# Рекомендуемый cron на Orange Pi 5 (от root или пользователя группы docker):
#   15 3 * * * /srv/ro_system/stack/scripts/backup_ro_storage.sh >> /var/log/ro_backup.log 2>&1
# =============================================================================
set -euo pipefail

STACK_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BACKUP_ROOT="/srv/ro_system/backups"
RETENTION_DAYS=30
TS="$(date +%Y%m%d_%H%M%S)"
DEST_INFLUX="/backups/influx_${TS}"
DEST_HOST="${BACKUP_ROOT}/ro_backup_${TS}.tar.gz"

# Загрузка INFLUXDB_ADMIN_TOKEN из .env
if [[ -f "${STACK_DIR}/.env" ]]; then
    # shellcheck disable=SC1091
    source "${STACK_DIR}/.env"
fi

mkdir -p "${BACKUP_ROOT}"

echo "[$(date -Is)] 1/3 Создание горячего снимка InfluxDB 2.x..."
docker exec ro_influxdb influx backup "${DEST_INFLUX}" --token "${INFLUXDB_ADMIN_TOKEN}"

echo "[$(date -Is)] 2/3 Упаковка снимка InfluxDB и базы retained-сообщений Mosquitto..."
tar -czf "${DEST_HOST}" \
    -C "${BACKUP_ROOT}" "influx_${TS}" \
    -C /srv/ro_system/mosquitto data

rm -rf "${BACKUP_ROOT}/influx_${TS}"

echo "[$(date -Is)] 3/3 Очистка архивов старше ${RETENTION_DAYS} суток..."
find "${BACKUP_ROOT}" -maxdepth 1 -name "ro_backup_*.tar.gz" -mtime "+${RETENTION_DAYS}" -delete

echo "[$(date -Is)] Готово: ${DEST_HOST} ($(du -h "${DEST_HOST}" | cut -f1))"
