# Инструкция по настройке MQTT-брокера и системы хранения данных на сервере Orange Pi 5 (`RO_system`)

Пошаговое руководство по развёртыванию, защите и обслуживанию серверного узла сбора телеметрии и обмена командами для двухступенчатой опытно-промышленной установки обратного осмоса:
- **Платформа:** одноплатный сервер **Orange Pi 5** (`RK3588S`, ARM64 / `aarch64`) + **M.2 NVMe SSD** + питание **5 В DC** от выделенного блока питания **Mean Well `MDR-40-5`**.
- **Программный стек (Docker Compose v2):**
  - **Eclipse Mosquitto `2.0`** — центральный MQTT-брокер с сохранением `retained`-сообщений на NVMe SSD, парольной аутентификацией и списком контроля доступа (ACL);
  - **Telegraf `1.32`** — агент потокового парсинга всех JSON/LWT-топиков контроллера (`json_v2`) с буфером на 50 000 метрик и безопасной обработкой `null`-полей отключённых датчиков;
  - **InfluxDB `2.7`** — СУБД временных рядов с двухуровневым хранением: оперативный сырой буфер `ro_telemetry_raw` (шаг 5 с, хранение 90 суток) и бессрочный почасовой архив `ro_telemetry_1h` для анализа ресурса и селективности мембран `BW-4040`.

---

## Содержание

1. [Архитектура и состав готовых конфигурационных файлов](#1-архитектура-и-состав-готовых-конфигурационных-файлов)
2. [Аппаратная подготовка Orange Pi 5: питание 5 В и NVMe SSD](#2-аппаратная-подготовка-orange-pi-5-питание-5-в-и-nvme-ssd)
3. [Базовая настройка ОС: статический IP, время и файрвол](#3-базовая-настройка-ос-статический-ip-время-и-файрвол)
4. [Установка Docker Engine и перенос данных Docker на NVMe SSD](#4-установка-docker-engine-и-перенос-данных-docker-на-nvme-ssd)
5. [Настройка MQTT-брокера Eclipse Mosquitto (пароли, ACL, persistence)](#5-настройка-mqtt-брокера-eclipse-mosquitto-пароли-acl-persistence)
6. [Запуск стека и настройка InfluxDB 2.7 (бакеты, токены, даунсэмплинг)](#6-запуск-стека-и-настройка-influxdb-27-бакеты-токены-даунсэмплинг)
7. [Схема таблиц InfluxDB и выгрузка экспериментальных данных (Flux / CSV)](#7-схема-таблиц-influxdb-и-выгрузка-экспериментальных-данных-flux--csv)
8. [Подключение ПЛК ESP32-S3, панели ESP32-P4 HMI и Home Assistant](#8-подключение-плк-esp32-s3-панели-esp32-p4-hmi-и-home-assistant)
9. [Приёмочная проверка, резервное копирование и устранение неполадок](#9-приёмочная-проверка-резервное-копирование-и-устранение-неполадок)
10. [Сетевое обновление прошивок контроллера и экрана (OTA)](#10-сетевое-обновление-прошивок-контроллера-и-экрана-ota)

---

## Быстрый автоматический запуск за 3 минуты (Рекомендуется для ПНЛ)

Для исключения ручной генерации паролей, токенов и прав `1883:1883` в состав каталога `server/` включены скрипты полной автоматизации:

1. **На роутере `MikroTik`** (опционально — система также работает в любой DHCP-сети через `mDNS` `*.local`): выполните блоки из [`mikrotik_ro_setup.rsc`](./mikrotik_ro_setup.rsc) для включения локального NTP-сервера и автофиксации статических IP по именам хостов `ro-server` (`.10`), `ro-plant` (`.20`) и `ro-hmi` (`.21`) без ручного переписывания MAC-адресов.
2. **На сервере `Orange Pi 5`** (после установки Docker Engine) запустите **одну команду**:
   ```bash
   chmod +x scripts/*.sh
   ./scripts/bootstrap_orangepi.sh
   ```
   Скрипт автоматически подготовит каталоги на NVMe SSD (`/srv/ro_system`), выставит `UID:GID = 1883:1883`, настроит `mDNS` (`ro-server.local`), сгенерирует криптостойкие пароли и файл `mosquitto/config/passwd`, поднимет контейнеры, дождётся `healthy` от InfluxDB 2.7, создаст архивный бакет `ro_telemetry_1h`, выпустит ограниченный `write-only` токен для Telegraf, зарегистрирует задачу `downsample_1h.flux`, включит ежедневный `cron`-бэкап и сохранит все пароли в `/srv/ro_system/CREDENTIALS.txt`.
3. **Включите питание шкафа `24 В`** и одной командой привяжите ПЛК (`ro-plant.local`) и сенсорный экран (`ro-hmi.local`) к брокеру по сети (запись в `NVS` без перепрошивки по USB):
   ```bash
   ./scripts/provision_devices.sh
   ```
   *(Подробные разделы 2–10 ниже описывают внутреннее устройство стека и ручную настройку для углублённого администрирования).*

---

## 1. Архитектура и состав готовых конфигурационных файлов

В системе автоматизации **отсутствует прямое соединение** между контроллером `Waveshare ESP32-S3-POE-ETH-8DI-8RO` и панелью оператора `Waveshare ESP32-P4-NANO + 10.1" DSI`. Все три узла внутри шкафа подключены медными патч-кордами Ethernet (без использования PoE) к промышленному 5-портовому неуправляемому коммутатору на DIN-рейке **`MyPads 5*100Mb`** (питание `24 В DC` от `DRA-60-24`), порт uplink которого соединён с внешним маршрутизатором **`MikroTik`** (`192.168.88.1/24`, DHCP-резервирование по MAC-адресам).

```mermaid
flowchart LR
    EXT["Внешняя сеть"] <--> MT["Внешний роутер MikroTik\n192.168.88.1/24 (DHCP)"]
    MT <-->|"Port 1 (Uplink)"| SW["MyPads 5*100Mb\nDIN-рейка, 24 В DC\n(без PoE)"]
    PLC["ПЛК ESP32-S3\n192.168.88.20 (ro_plant)\n24 В DC от DRA-60-24"]
    HMI["Панель HMI ESP32-P4 10.1\"\n192.168.88.21 (ro_hmi)\nDC-DC 24->5 В"]

    subgraph OPI["Сервер Orange Pi 5 — 192.168.88.10 (питание 5 В от MDR-40-5, NVMe SSD)"]
        MOSQ["Eclipse Mosquitto 2.0\nTCP :1883\nACL + Persistence"]
        TEL["Telegraf 1.32\njson_v2 парсер\n(Read-Only MQTT)"]
        INF["InfluxDB 2.7 — TCP :8086\n• ro_telemetry_raw (90 сут, 5 с)\n• ro_telemetry_1h (бессрочно, 1 ч)"]
        OTA["Nginx OTA Files\nTCP :8088 (/srv/ro_system/ota)"]
    end

    PLC <-->|"Статус, аварии, 3ф энергия,\nкоманды, уставки"| SW
    HMI <-->|"Мнемосхема, уставки,\nsync, silence"| SW
    SW <--> MOSQ
    SW <--> OTA
    MOSQ -->|"Подписка ro_plant/#,\nro_hmi/#"| TEL
    TEL -->|"Batch write\nраз в 5 с"| INF
```

### Состав каталога `server/`

Все файлы готовы к копированию на Orange Pi 5 в каталог `/srv/ro_system/stack`:

| Файл | Назначение |
|---|---|
| [`docker-compose.yml`](./docker-compose.yml) | Описание контейнеров `ro_mosquitto`, `ro_influxdb`, `ro_telegraf`, healthcheck-проверок и ротации логов (`3 × 10 МБ`) |
| [`.env.example`](./.env.example) | Шаблон секретов, учётных записей, организации и сроков хранения InfluxDB/Telegraf |
| [`mosquitto/config/mosquitto.conf`](./mosquitto/config/mosquitto.conf) | Конфигурация брокера: порт `1883`, `persistence true` на NVMe SSD, привязка `passwd` и `acl.conf` |
| [`mosquitto/config/acl.conf`](./mosquitto/config/acl.conf) | Правила разграничения доступа по топикам для `ro_plant`, `ro_hmi`, `telegraf` (read-only) и `homeassistant` |
| [`telegraf/telegraf.conf`](./telegraf/telegraf.conf) | Конфигурация парсинга всех 9 групп MQTT-топиков ПЛК и HMI в 10 измерений (`_measurement`) InfluxDB |
| [`influxdb/downsample_1h.flux`](./influxdb/downsample_1h.flux) | Почасовая Flux-задача агрегации (`mean`, `min`, `max`, `last`, `spread`) из `ro_telemetry_raw` в вечный архив `ro_telemetry_1h` |
| [`scripts/bootstrap_orangepi.sh`](./scripts/bootstrap_orangepi.sh) | **Автоустановка за 1 команду:** права `1883:1883`, `mDNS` `ro-server.local`, генерация паролей/токенов, запуск стека, создание бакетов и задачи Flux |
| [`scripts/provision_devices.sh`](./scripts/provision_devices.sh) | **Автопривязка плат по сети:** находит `ro-plant.local` и `ro-hmi.local` и прописывает в их `NVS` адрес и пароли MQTT/OTA |
| [`mikrotik_ro_setup.rsc`](./mikrotik_ro_setup.rsc) | Скрипт RouterOS для внешнего роутера `MikroTik` (NTP-сервер, локальный DNS и автопривязка IP `.10 / .20 / .21` по `host-name`) |
| [`scripts/backup_ro_storage.sh`](./scripts/backup_ro_storage.sh) | Скрипт горячего ежедневного бэкапа InfluxDB + базы `mosquitto.db` с ротацией архивов за 30 суток |

---

## 2. Аппаратная подготовка Orange Pi 5: питание 5 В и NVMe SSD

### 2.1 Проверка выделенного блока питания Mean Well `MDR-40-5`

Сервер `Orange Pi 5` не поддерживает переговоры USB Power Delivery (USB-PD) и требует стабильных **5 В DC** с током до `4 А` при пиковой нагрузке на CPU/NVMe. В шкафу автоматизации для него выделен отдельный промышленный БП на DIN-рейке **Mean Well `MDR-40-5`** (5 В, 6.0 А, 30 Вт).

> [!CAUTION]
> **Перед первым подключением кабеля USB Type-C к Orange Pi 5** обязательно измерьте выходное напряжение на клеммах `+V / -V` блока `MDR-40-5` мультиметром! Подстроечным резистором `+V ADJ` выставьте **`5.10–5.15 В DC`** (для компенсации падения напряжения на проводах и разъёме Type-C). **Категорически запрещается превышать `5.25 В`** — это приведёт к пробою контроллера питания `RK806-1` на плате сервера.

- Подключайте кабель питания строго в **нижний порт USB Type-C** с маркировкой `5V 4A` (верхний Type-C предназначен для DisplayPort/данных).
- Используйте короткий кабель питания (`≤ 0.5–1.0 м`) с жилами сечением не менее **`0.75 мм²`** (AWG 18) или сдвоенными жилами `2 × 0.5 мм²` от клеммника `XT4` шкафа.

### 2.2 Установка и разметка M.2 NVMe SSD

> [!IMPORTANT]
> **Не размещайте базу InfluxDB и `mosquitto.db` на карте microSD!** Контроллер публикует пакет из ~20 MQTT-топиков каждые 5 секунд (~345 000 сообщений в сутки). На карте microSD такой поток вызывает деградацию и отказ flash-ячеек за 1–3 месяца непрерывной работы.

Рекомендуется установить в слот M.2 M-Key (снизу платы Orange Pi 5, форм-фактор `2230` или `2242`, либо `2280` на выносной стойке) накопитель **NVMe SSD 128–512 ГБ**.

**Вариант А (рекомендуемый):** перенос всей корневой ОС Armbian на NVMe SSD встроенной утилитой:
```bash
sudo armbian-install
# Выберите: Boot from SPI — system on SATA, USB or NVMe -> раздел /dev/nvme0n1p1 (ext4)
```
В этом случае каталог `/srv/ro_system` будет находиться непосредственно на NVMe SSD.

**Вариант Б (ОС загружается с microSD, данные и Docker — на отдельном NVMe SSD):**
1. Проверьте обнаружение диска и создайте раздел `ext4`:
   ```bash
   lsblk -f
   sudo parted -s /dev/nvme0n1 mklabel gpt mkpart primary ext4 1MiB 100%
   sudo mkfs.ext4 -L ro_nvme /dev/nvme0n1p1
   ```
2. Подключите раздел в `/srv/ro_system` с опцией `noatime` (снижает лишние операции записи на SSD):
   ```bash
   sudo mkdir -p /srv/ro_system
   echo "LABEL=ro_nvme  /srv/ro_system  ext4  defaults,noatime,nofail  0  2" | sudo tee -a /etc/fstab
   sudo mount -a
   df -hT /srv/ro_system
   ```

### 2.3 Создание структуры каталогов данных и назначение UID/GID

Официальный образ `eclipse-mosquitto:2.0` работает внутри контейнера от системного пользователя `mosquitto` с фиксированным **`UID=1883` и `GID=1883`**. Если не назначить владельца каталогам `data` и `log`, брокер завершится с ошибкой `Error: Unable to open /mosquitto/log/mosquitto.log for writing`.

Выполните на Orange Pi 5:
```bash
sudo mkdir -p \
  /srv/ro_system/stack \
  /srv/ro_system/mosquitto/data \
  /srv/ro_system/mosquitto/log \
  /srv/ro_system/influxdb/data \
  /srv/ro_system/influxdb/config \
  /srv/ro_system/ota \
  /srv/ro_system/backups \
  /srv/ro_system/docker

# Права для контейнера eclipse-mosquitto:2.0 (UID:GID = 1883:1883)
sudo chown -R 1883:1883 /srv/ro_system/mosquitto
sudo chmod 750 /srv/ro_system/mosquitto/data /srv/ro_system/mosquitto/log

# Права на каталоги стека и OTA-прошивок текущему администратору (например, orangepi)
sudo chown -R "$USER":"$USER" /srv/ro_system/stack /srv/ro_system/ota
```

---

## 3. Базовая настройка ОС: статический IP, время и файрвол

Рекомендуемая ОС: **Armbian Bookworm / Noble (Server, ядро 6.1 LTS)** или **Ubuntu Server 22.04 / 24.04 LTS (ARM64)**.

### 3.1 Назначение фиксированного IP-адреса (`192.168.88.10/24` на MikroTik / ОС)

> [!IMPORTANT]
> В проекте принята стандартная подсеть внешнего маршрутизатора **`MikroTik`**: **`192.168.88.0/24`** (шлюз `192.168.88.1`). В прошивках контроллера `ESP32-S3` и экрана `ESP32-P4` заводской адрес MQTT-брокера уже установлен в **`mqtt://192.168.88.10:1883`**.
> Рекомендуемая таблица DHCP-резервирования на `MikroTik` (`IP -> DHCP Server -> Leases -> Make Static`):
> - `192.168.88.10` — сервер **Orange Pi 5** (Mosquitto `:1883`, InfluxDB `:8086`, OTA `:8088`);
> - `192.168.88.20` — контроллер **Waveshare ESP32-S3-POE-ETH-8DI-8RO**;
> - `192.168.88.21` — панель **Waveshare ESP32-P4-NANO HMI**.

Для независимости от перезагрузки роутера рекомендуется также закрепить адрес `192.168.88.10/24` локально в NetworkManager (`nmcli` — стандарт в Armbian):
```bash
# Узнайте точное имя проводного подключения (обычно "Wired connection 1" или "eth0")
nmcli connection show

# Назначьте статический адрес 192.168.88.10/24, шлюз MikroTik 192.168.88.1 и DNS
sudo nmcli connection modify "Wired connection 1" \
  ipv4.method manual \
  ipv4.addresses 192.168.88.10/24 \
  ipv4.gateway 192.168.88.1 \
  ipv4.dns "192.168.88.1 8.8.8.8"

sudo nmcli connection up "Wired connection 1"
ip -4 addr show
```

*(Если используется Ubuntu Server с `netplan`, укажите `addresses: [192.168.88.10/24]` в `/etc/netplan/01-netcfg.yaml` и выполните `sudo netplan apply`).*

### 3.2 Синхронизация системного времени (NTP)

Все точки телеметрии в InfluxDB индексируются по системному времени сервера Orange Pi 5 в момент приёма MQTT-пакета агентом Telegraf. Убедитесь, что служба точного времени активна:
```bash
sudo timedatectl set-timezone Europe/Moscow
sudo apt-get update && sudo apt-get install -y chrony
sudo systemctl enable --now chrony
chronyc tracking
```

### 3.3 Настройка межсетевого экрана (`ufw`)

Разрешите доступ к портам MQTT (`1883`), InfluxDB (`8086`), OTA (`8088`) и Home Assistant (`8123`) только из локальной технологической сети `MikroTik` (`192.168.88.0/24`):
```bash
sudo apt-get install -y ufw
sudo ufw allow 22/tcp comment "SSH Admin"
sudo ufw allow from 192.168.88.0/24 to any port 1883 proto tcp comment "RO MQTT Mosquitto"
sudo ufw allow from 192.168.88.0/24 to any port 8086 proto tcp comment "RO InfluxDB v2"
sudo ufw allow from 192.168.88.0/24 to any port 8088 proto tcp comment "RO OTA Firmware HTTP"
sudo ufw allow from 192.168.88.0/24 to any port 8123 proto tcp comment "Home Assistant"
sudo ufw enable
sudo ufw status numbered
```

---

## 4. Установка Docker Engine и перенос данных Docker на NVMe SSD

1. Установите официальный **Docker Engine** и плагин **Docker Compose v2** под архитектуру `arm64`:
   ```bash
   sudo apt-get update
   sudo apt-get install -y ca-certificates curl gnupg openssl

   curl -fsSL https://get.docker.com | sudo sh
   sudo usermod -aG docker "$USER"
   ```
   *(После добавления пользователя в группу `docker` переподключитесь по SSH).*

2. Направьте хранилище образов и томов Docker на NVMe SSD (`/srv/ro_system/docker`) и включите глобальное ограничение журналов:
   ```bash
   sudo mkdir -p /etc/docker
   cat <<'EOF' | sudo tee /etc/docker/daemon.json
   {
     "data-root": "/srv/ro_system/docker",
     "log-driver": "json-file",
     "log-opts": {
       "max-size": "10m",
       "max-file": "3"
     }
   }
   EOF

   sudo systemctl enable docker
   sudo systemctl restart docker
   docker info | grep "Docker Root Dir"
   ```

3. Скопируйте содержимое каталога `server/` из репозитория проекта на сервер Orange Pi 5 в `/srv/ro_system/stack/` (например, с рабочей станции по `scp`):
   ```bash
   # Выполняется на рабочей станции разработчика:
   scp -r system/server/. orangepi@192.168.88.10:/srv/ro_system/stack/
   ```
   Либо при клонировании репозитория непосредственно на сервере скопируйте файлы командой `cp -a`. Убедитесь, что скрипт бэкапа исполняемый:
   ```bash
   chmod +x /srv/ro_system/stack/scripts/backup_ro_storage.sh
   ```

---

## 5. Настройка MQTT-брокера Eclipse Mosquitto (пароли, ACL, persistence)

### 5.1 Матрица учётных записей и прав доступа (`acl.conf`)

Файл [`acl.conf`](./mosquitto/config/acl.conf) реализует принцип минимальных привилегий — скомпрометированный или неверно настроенный сборщик метрик физически не способен включить насосы высокого давления или ТЭН:

| Логин MQTT | Узел | Разрешено ЧТЕНИЕ (`read`) | Разрешена ЗАПИСЬ (`write`) |
|---|---|---|---|
| `ro_plant` | ПЛК `ESP32-S3` | `ro_plant/#` | `ro_plant/#`, `homeassistant/#` |
| `ro_hmi` | Панель `ESP32-P4 HMI` | `ro_plant/status/#`, `ro_plant/alarms`, `ro_plant/availability`, `ro_hmi/availability` | `ro_plant/command/#`, `ro_plant/settings/#`, `ro_hmi/availability` |
| `telegraf` | Агент записи в БД | `ro_plant/#`, `ro_hmi/#`, `$SYS/#` | **Запрещена любая запись** |
| `homeassistant` | Сервер Home Assistant | `ro_plant/#`, `ro_hmi/#`, `homeassistant/#` | `ro_plant/command/#`, `ro_plant/settings/#`, `homeassistant/#` |

### 5.2 Создание файла паролей `mosquitto/config/passwd`

Чтобы не устанавливать лишние пакеты на хост-систему, сгенерируйте хеши паролей (PBKDF2-SHA512) штатной утилитой `mosquitto_passwd` внутри одноразового контейнера `eclipse-mosquitto:2.0`.

Перейдите в `/srv/ro_system/stack` и выполните (заменив пароли на собственные):
```bash
cd /srv/ro_system/stack

# 1. Создаём новый файл passwd с первым пользователем ro_plant (флаг -c)
docker run --rm -v "$PWD/mosquitto/config:/mosquitto/config" eclipse-mosquitto:2.0 \
  mosquitto_passwd -c -b /mosquitto/config/passwd ro_plant 'StrongPass_PLC_2026'

# 2. Добавляем остальных трёх клиентов (БЕЗ флага -c!)
docker run --rm -v "$PWD/mosquitto/config:/mosquitto/config" eclipse-mosquitto:2.0 \
  mosquitto_passwd -b /mosquitto/config/passwd ro_hmi 'StrongPass_HMI_2026'

docker run --rm -v "$PWD/mosquitto/config:/mosquitto/config" eclipse-mosquitto:2.0 \
  mosquitto_passwd -b /mosquitto/config/passwd telegraf 'StrongPass_Telegraf_2026'

docker run --rm -v "$PWD/mosquitto/config:/mosquitto/config" eclipse-mosquitto:2.0 \
  mosquitto_passwd -b /mosquitto/config/passwd homeassistant 'StrongPass_HA_2026'

# 3. Устанавливаем строгие права доступа (требование Mosquitto 2.0+)
sudo chown 1883:1883 mosquitto/config/passwd mosquitto/config/acl.conf
sudo chmod 0600 mosquitto/config/passwd mosquitto/config/acl.conf
```

> [!TIP]
> **Стендовый режим без паролей (только на время первого включения в изолированной сети):**
> Если требуется сначала проверить связь с неперенастроенными платами без логина/пароля, в файле [`mosquitto.conf`](./mosquitto/config/mosquitto.conf) временно закомментируйте строки `allow_anonymous false`, `password_file`, `acl_file` и раскомментируйте `allow_anonymous true`, а в `.env` оставьте `MQTT_TELEGRAF_USER=` и `MQTT_TELEGRAF_PASSWORD=` пустыми. После проверки обязательно верните авторизацию.

### 5.3 Роль `persistence true` для корректной работы HMI и Home Assistant

В [`mosquitto.conf`](./mosquitto/config/mosquitto.conf) включено сохранение базы брокера в `/srv/ro_system/mosquitto/data/mosquitto.db` (`autosave_interval 300` — сброс на NVMe раз в 5 минут и штатно при остановке контейнера). Это гарантирует сохранение критичных `retained`-сообщений:
- `ro_plant/status/config/{pressure,doser,washing,timeouts,kws}` — подтверждённые контроллером уставки;
- `ro_plant/status/state` — текущий режим конечного автомата (`IDLE`, `AUTO`, `WASHING`, `MANUAL`, `FAULT`);
- `ro_plant/availability` и `ro_hmi/availability` — статусы узлов `online` / `offline` (LWT);
- `homeassistant/{sensor,binary_sensor}/ro_plant/*/config` — пакеты автообнаружения Home Assistant (включая трёхфазные показатели электропотребления `KWS-306L` и 3 кондуктометра `-100Т`).

---

## 6. Запуск стека и настройка InfluxDB 2.7 (бакеты, токены, даунсэмплинг)

### 6.1 Подготовка файла секретов `.env`

1. Создайте рабочий `.env` из шаблона и закройте к нему доступ посторонним пользователям:
   ```bash
   cd /srv/ro_system/stack
   cp .env.example .env
   chmod 600 .env
   ```
2. Сгенерируйте 64-символьный административный токен первичной инициализации InfluxDB:
   ```bash
   openssl rand -hex 32
   ```
3. Откройте `.env` (`nano .env`) и заполните переменные:
   - `INFLUXDB_ADMIN_USER=ro_admin`
   - `INFLUXDB_ADMIN_PASSWORD=<надёжный пароль администратора Web UI InfluxDB>`
   - `INFLUXDB_ORG=ro_plant_org`
   - `INFLUXDB_BUCKET_RAW=ro_telemetry_raw`
   - `INFLUXDB_RETENTION_RAW=90d`
   - `INFLUXDB_ADMIN_TOKEN=<сгенерированная строка openssl rand -hex 32>`
   - `INFLUXDB_TELEGRAF_TOKEN=<на первый запуск вставьте тот же токен, на шаге 6.3 заменим на write-only>`
   - `MQTT_TELEGRAF_USER=telegraf`
   - `MQTT_TELEGRAF_PASSWORD=StrongPass_Telegraf_2026` *(пароль из шага 5.2)*

### 6.2 Первый запуск контейнеров

```bash
cd /srv/ro_system/stack
docker compose up -d
docker compose ps
```

Через 15–30 секунд все сервисы должны перейти в состояние `Up` / `(healthy)`:
- `ro_mosquitto` — слушает `0.0.0.0:1883`;
- `ro_influxdb` — Web UI и HTTP API доступны по адресу `http://192.168.88.10:8086`;
- `ro_telegraf` — подключён к `tcp://mosquitto:1883` и готов записывать точки в `http://influxdb:8086`.

### 6.3 Создание долгосрочного бакета, разделение токенов и запуск почасовой агрегации

Загрузите переменные из `.env` в текущую сессию терминала и выполните настройку внутри контейнера `ro_influxdb`:

```bash
cd /srv/ro_system/stack
set -a && source .env && set +a

# 1. Создаём бессрочный архивный бакет ro_telemetry_1h (--retention 0)
docker exec ro_influxdb influx bucket create \
  --name ro_telemetry_1h \
  --org "${INFLUXDB_ORG}" \
  --retention 0 \
  --token "${INFLUXDB_ADMIN_TOKEN}"

# 2. Получаем ID бакетов ro_telemetry_raw и ro_telemetry_1h
RAW_ID=$(docker exec ro_influxdb influx bucket list --name "${INFLUXDB_BUCKET_RAW}" --org "${INFLUXDB_ORG}" --token "${INFLUXDB_ADMIN_TOKEN}" --hide-headers | awk '{print $1}')
ARCH_ID=$(docker exec ro_influxdb influx bucket list --name ro_telemetry_1h --org "${INFLUXDB_ORG}" --token "${INFLUXDB_ADMIN_TOKEN}" --hide-headers | awk '{print $1}')
echo "RAW_ID=${RAW_ID}, ARCH_ID=${ARCH_ID}"

# 3. Выпускаем ограниченный WRITE-ONLY токен для Telegraf (запись только в ro_telemetry_raw)
docker exec ro_influxdb influx auth create \
  --org "${INFLUXDB_ORG}" \
  --write-bucket "${RAW_ID}" \
  --description "telegraf_write_only_ro_raw" \
  --token "${INFLUXDB_ADMIN_TOKEN}"

# 4. Выпускаем READ-ONLY токен для аналитики (Python / Jupyter / CSV / Grafana) на оба бакета
docker exec ro_influxdb influx auth create \
  --org "${INFLUXDB_ORG}" \
  --read-bucket "${RAW_ID}" \
  --read-bucket "${ARCH_ID}" \
  --description "analyst_read_only_ro_buckets" \
  --token "${INFLUXDB_ADMIN_TOKEN}"
```

Скопируйте выведенный в пункте 3 токен `telegraf_write_only_ro_raw`, замените им значение `INFLUXDB_TELEGRAF_TOKEN=...` в файле `.env` и пересоздайте только контейнер `telegraf`:
```bash
nano .env
docker compose up -d telegraf
```

5. **Зарегистрируйте почасовую задачу даунсэмплинга** из файла [`downsample_1h.flux`](./influxdb/downsample_1h.flux):
```bash
docker exec -i ro_influxdb influx task create \
  --org "${INFLUXDB_ORG}" \
  --token "${INFLUXDB_ADMIN_TOKEN}" - < influxdb/downsample_1h.flux

# Проверка зарегистрированной задачи:
docker exec ro_influxdb influx task list --org "${INFLUXDB_ORG}" --token "${INFLUXDB_ADMIN_TOKEN}"
```
Теперь каждый час (со смещением `+2m`) InfluxDB автоматически рассчитывает `mean`, `min` и `max` по всем физическим каналам (`ro_analog`, `ro_flow`, `ro_conductivity`, `ro_power`, `ro_telemetry`), а также сохраняет показания на конец часа (`agg = "last"`) и фактическое почасовое потребление электроэнергии `ΔкВт·ч` и воды `Δм³` (`agg = "spread"`) в бессрочный архив `ro_telemetry_1h`.

---

## 7. Схема таблиц InfluxDB и выгрузка экспериментальных данных (Flux / CSV)

### 7.1 Справочник измерений (`_measurement`) в InfluxDB

Конфигурация [`telegraf.conf`](./telegraf/telegraf.conf) полностью синхронизирована с кодом публикации контроллера (`Controller/components/mqtt_app/mqtt_publish.c`). Во всех числовых полях датчиков указано `optional = true`: когда прибор отключён или в обрыве, контроллер передаёт JSON `null` (а не ложный `0.0`), и Telegraf записывает флаг отказа (`fault=true` / `ok=false` / `online=false`), **не искажая нулями средние значения давления, расхода и селективности**.

| `_measurement` | Исходные MQTT-топики | Теги (`tags`) | Поля (`_field`) и типы | Период |
|---|---|---|---|---|
| `ro_analog` | `ro_plant/status/analog/{P1,P2,P3,P4,T}` | `channel` (`P1..P4`, `T`), `unit` (`bar`, `C`) | `value` (float, опц.: `P1,P2=0..6`, `P3=0..40`, `P4=0..10 бар`, `T=0..100 °C`), `fault` (bool) | 5 с |
| `ro_flow` | `ro_plant/status/flow/{Q1,Q2,Q3,Q4}` | `channel` (`Q1..Q4`) | `flow` (float, м³/ч), `volume` (float, м³), `ok` (bool) | 5 с |
| `ro_conductivity` | `ro_plant/status/conductivity/{s1,s2,s3}` | `channel` (`s1..s3`, 3 датчика `-100Т`) | `conductivity` (float, мкСм/см), `temperature` (float, °C), `ok` (bool) | 5 с |
| `ro_power` | `ro_plant/status/power/mains` | `meter` (`mains`, вводной 3ф `KWS-306L`) | `ua, ub, uc` (В), `ia, ib, ic` (А), `pa, pb, pc, p_total` (Вт), `energy_total, ea, eb, ec` (кВт·ч), `pf` (cos φ), `freq` (Гц), `temp` (°C), `alarm_flags` (int), `relay` (bool), `online` (bool) | 5 с |
| `ro_telemetry` | `ro_plant/status/telemetry` | `plant` | `filter_dp` (бар), `stage1_feed` (м³/ч), `recovery2` (%), `recovery_sys` (%), `sel1` (%), `sel2` (%) | 5 с |
| `ro_state` | `ro_plant/status/state` | `plant` | `state` (str), `auto_sub` (str), `wash_sub` (str), `fault_flags` (int) | 5 с / событие |
| `ro_control` | `ro_plant/status/{io,doser,interlocks}` | `subtopic` (`io`, `doser`, `interlocks`) | `di` (int), `do` (int), `doser_state` (str), `doser_enabled` (bool), `interlock_flags` (int), `estop` (bool), `filter_warn` (bool) | 5 с |
| `ro_diagnostics` | `ro_plant/status/diagnostics` | `addr` (`1, 2, 10, 11, 20` — 5 устр. RS-485 `9600 8N2`) | `heap_free` (int), `heap_min` (int), `uptime_s` (int), `wdt_stale` (int), `errors` (int), `online` (bool) | 30 с |
| `ro_alarms` | `ro_plant/alarms` | `cat` (`CRITICAL..INFO`), `code` (`ESTOP`, `P3_HIGH`, `MAINS_V_OOR`...) | `alarm_id` (int), `uptime_ts_s` (int), `value` (float), `active` (bool) | По событию (QoS 1) |
| `ro_availability` | `ro_plant/availability`, `ro_hmi/availability` | `node` (`ro_plant`, `ro_hmi`) | `value` (`"online"` / `"offline"`) | LWT (QoS 1) |
| `ro_ota` | `ro_plant/status/ota`, `ro_hmi/status/ota` | `node`, `partition` | `state` (str), `version` (str), `progress` (int), `error` (str) | Retained (QoS 1) |

> [!NOTE]
> **Оценка расхода места на NVMe SSD:** при интервале публикации 5 с (~17 280 циклов в сутки) сжатый движок TSM в InfluxDB 2.7 занимает около **4–6 МБ в сутки** (~350–550 МБ за полный 90-дневный цикл `ro_telemetry_raw`). Долгосрочный почасовой архив `ro_telemetry_1h` занимает менее **25 МБ в год**.

### 7.2 Готовые примеры Flux-запросов (для Web UI `http://192.168.88.10:8086` → Data Explorer)

**1. График давлений `P1..P4` за последние 6 часов:**
```flux
from(bucket: "ro_telemetry_raw")
  |> range(start: -6h)
  |> filter(fn: (r) => r._measurement == "ro_analog" and r._field == "value")
  |> filter(fn: (r) => r.channel == "P1" or r.channel == "P2" or r.channel == "P3" or r.channel == "P4")
  |> aggregateWindow(every: 30s, fn: mean, createEmpty: false)
```

**2. Сравнение селективности (`sel1`, `sel2`) и общего извлечения (`recovery_sys`) за 30 суток по почасовому архиву:**
```flux
from(bucket: "ro_telemetry_1h")
  |> range(start: -30d)
  |> filter(fn: (r) => r._measurement == "ro_telemetry" and r.agg == "mean")
  |> filter(fn: (r) => r._field == "sel1" or r._field == "sel2" or r._field == "recovery_sys")
```

**3. Трёхфазная мощность (`p_total`, `pa`, `pb`, `pc`) и фазные напряжения (`ua`, `ub`, `uc`) вводного счётчика `KWS-306L`:**
```flux
from(bucket: "ro_telemetry_raw")
  |> range(start: -12h)
  |> filter(fn: (r) => r._measurement == "ro_power")
  |> filter(fn: (r) => r._field == "p_total" or r._field == "pa" or r._field == "pb" or r._field == "pc"
                    or r._field == "ua" or r._field == "ub" or r._field == "uc")
  |> aggregateWindow(every: 1m, fn: mean, createEmpty: false)
```

**4. Посуточный учёт энергопотребления установки (`кВт·ч` в сутки, суммарно и по фазам `L1/L2/L3`) за 30 дней:**
```flux
from(bucket: "ro_telemetry_1h")
  |> range(start: -30d)
  |> filter(fn: (r) => r._measurement == "ro_power" and r.agg == "spread")
  |> filter(fn: (r) => r._field == "energy_total" or r._field == "ea" or r._field == "eb" or r._field == "ec")
  |> aggregateWindow(every: 1d, fn: sum, createEmpty: false)
```

**4. Журнал всех аварий и предупреждений за последние 7 суток:**
```flux
from(bucket: "ro_telemetry_raw")
  |> range(start: -7d)
  |> filter(fn: (r) => r._measurement == "ro_alarms")
  |> pivot(rowKey: ["_time"], columnKey: ["_field"], valueColumn: "_value")
  |> sort(columns: ["_time"], desc: true)
```

### 7.3 Выгрузка данных эксперимента в CSV-файл (для Excel / Python / MATLAB)

Чтобы выгрузить сводную таблицу эксперимента за конкретный временной интервал (с выравниванием каналов по сетке 10 секунд в столбцы одной таблицы), выполните на сервере или удалённо с read-only токеном:

```bash
docker exec ro_influxdb influx query \
  --org ro_plant_org \
  --token "<READ_ONLY_ТОКЕН>" \
  --raw '
from(bucket: "ro_telemetry_raw")
  |> range(start: 2026-12-21T08:00:00Z, stop: 2026-12-21T16:00:00Z)
  |> filter(fn: (r) =>
      (r._measurement == "ro_analog" and r._field == "value") or
      (r._measurement == "ro_flow" and r._field == "flow") or
      (r._measurement == "ro_conductivity" and r._field == "conductivity") or
      (r._measurement == "ro_power" and (r._field == "p_total" or r._field == "energy_total")) or
      (r._measurement == "ro_telemetry")
  )
  |> map(fn: (r) => ({ r with series: if exists r.channel then r.channel else r._field }))
  |> aggregateWindow(every: 10s, fn: mean, createEmpty: false)
  |> keep(columns: ["_time", "series", "_value"])
  |> pivot(rowKey: ["_time"], columnKey: ["series"], valueColumn: "_value")
' > /srv/ro_system/backups/experiment_2026_12_21.csv
```

---

## 8. Подключение ПЛК ESP32-S3, панели ESP32-P4 HMI и Home Assistant

### 8.1 Настройка основного контроллера `ESP32-S3-POE-ETH-8DI-8RO`

Контроллер хранит параметры MQTT в энергонезависимой памяти NVS и применяет их «на лету» без перезагрузки через HTTP REST API `POST /api/v1/config/mqtt`.

Выполните с любого компьютера в подсети `192.168.88.0/24` (подставив IP-адрес ПЛК, зарезервированный на `MikroTik`, например `192.168.88.20`):
```bash
curl -i -X POST "http://192.168.88.20/api/v1/config/mqtt" \
  -H "Content-Type: application/json" \
  -d '{
    "broker_uri": "mqtt://192.168.88.10:1883",
    "username": "ro_plant",
    "password": "StrongPass_PLC_2026",
    "client_id": "ro_plant",
    "publish_interval_s": 5,
    "enabled": 1
  }'
```
*(Если на контроллере включена HTTP Basic Auth через `/api/v1/config/web_auth`, добавьте флаг `-u admin:<пароль>`).*

> [!NOTE]
> В актуальном веб-интерфейсе контроллера (`www/app.js`) маскированное поле `"***"` автоматически сохраняет ранее записанный в NVS пароль при повторном сохранении формы. При смене пароля брокера введите новый пароль в поле `Password` или выполните `curl`-команду выше.

### 8.2 Настройка панели оператора `ESP32-P4-NANO + 10.1" DSI` (без перекомпиляции прошивки)

Панель оператора хранит URI брокера, логин, пароль и URL серверов OTA в энергонезависимом разделе **`NVS` (`hmi_cfg`)** и публикует в сети `mDNS`-имя **`http://ro-hmi.local/`** (DHCP hostname: `ro-hmi`). Доступны **3 способа настройки без подключения USB и без ESP-IDF**:

1. **Автоматически вместе с ПЛК (рекомендуется):** выполните на `Orange Pi 5` скрипт `./scripts/provision_devices.sh`.
2. **Через встроенную веб-страницу экрана (`http://ro-hmi.local/` или `http://192.168.88.21/`):** откройте адрес в браузере, заполните карточку **«1. Быстрая привязка MQTT и OTA»** (`mqtt://192.168.88.10:1883` или `mqtt://ro-server.local:1883`, логин `ro_hmi`, пароль из `/srv/ro_system/CREDENTIALS.txt`) и нажмите **«Сохранить в NVS и переподключить MQTT»** (или отправьте `POST http://ro-hmi.local/api/v1/config/mqtt`).
3. **Непосредственно с сенсорного экрана 10.1″:** перейдите во вкладку **«Настройки» → «Сеть»**, введите IP брокера (или нажмите кнопку **`ro-server.local`**) и нажмите **«Применить MQTT»**.

*(Дефолтные значения при чистом `NVS` задаются на этапе сборки в `idf.py menuconfig → RO HMI Configuration → MQTT Settings`; никогда не храните боевые пароли в версионируемом `sdkconfig.defaults`!).*

### 8.3 Подключение Home Assistant (опционально)

Если на том же сервере Orange Pi 5 развёрнут контейнер **Home Assistant**:
1. Откройте интерфейс Home Assistant (`http://192.168.88.10:8123`) → **Настройки** → **Устройства и службы** → **Добавить интеграцию** → **MQTT**.
2. Укажите параметры подключения:
   - **Брокер:** `192.168.88.10`
   - **Порт:** `1883`
   - **Имя пользователя:** `homeassistant`
   - **Пароль:** `StrongPass_HA_2026`
3. Поскольку контроллер публикует конфигурацию автообнаружения с флагом `retain = true` в `homeassistant/{sensor,binary_sensor}/ro_plant/*/config`, в Home Assistant мгновенно появится устройство **`RO Plant Controller`** со всеми сенсорами (давления `P1..P4`, расходы `Q1..Q4`, электропроводность `σ1..σ3`, трёхфазные показатели электросети и счётчик энергии `KWS-306L`, селективность, `E-STOP`, перепад на фильтре и диагностика памяти/аптайма).

---

## 9. Приёмочная проверка, резервное копирование и устранение неполадок

### 9.1 Чек-лист приёмочной проверки после запуска

Выполните на сервере Orange Pi 5:

1. **Проверка статуса узлов (LWT) и живого потока телеметрии в Mosquitto:**
   ```bash
   docker exec ro_mosquitto mosquitto_sub \
     -h 127.0.0.1 -p 1883 \
     -u telegraf -P 'StrongPass_Telegraf_2026' \
     -t 'ro_plant/availability' \
     -t 'ro_hmi/availability' \
     -t 'ro_plant/status/state' \
     -t 'ro_plant/status/telemetry' -v
   ```
   Ожидаемый вывод: `ro_plant/availability online`, `ro_hmi/availability online` и обновление JSON-пакетов каждые 5 секунд.

2. **Проверка механизма полной синхронизации (`ro_plant/command/sync`):**
   ```bash
   # Публикация СТРОГО ПУСТОГО payload (-n) от имени ro_hmi:
   docker exec ro_mosquitto mosquitto_pub \
     -h 127.0.0.1 -p 1883 \
     -u ro_hmi -P 'StrongPass_HMI_2026' \
     -t 'ro_plant/command/sync' -n -q 1
   ```
   Контроллер должен немедленно ответить внеочередной пачкой всех топиков `ro_plant/status/*`, `ro_plant/status/config/*` и активных аварий.

3. **Проверка отсутствия ошибок парсинга в Telegraf и наличия записей в InfluxDB:**
   ```bash
   # В логах Telegraf не должно быть строк [E!]:
   docker compose -f /srv/ro_system/stack/docker-compose.yml logs --tail=50 telegraf

   # Проверка количества записанных точек за последние 5 минут в InfluxDB:
   docker exec ro_influxdb influx query \
     --org ro_plant_org \
     --token "${INFLUXDB_ADMIN_TOKEN}" \
     'from(bucket: "ro_telemetry_raw") |> range(start: -5m) |> count() |> keep(columns: ["_measurement", "_field", "_value"])'
   ```

### 9.2 Настройка ежедневного резервного копирования (`cron`)

Скрипт [`backup_ro_storage.sh`](./scripts/backup_ro_storage.sh) без остановки сбора телеметрии снимает консистентный горячий снимок всех метаданных и бакетов InfluxDB (`influx backup`), упаковывает его вместе с `retained`-базой Mosquitto (`/srv/ro_system/mosquitto/data`) в сжатый архив `/srv/ro_system/backups/ro_backup_YYYYMMDD_HHMMSS.tar.gz` и удаляет архивы старше 30 дней.

1. Протестируйте ручной запуск:
   ```bash
   sudo /srv/ro_system/stack/scripts/backup_ro_storage.sh
   ls -lh /srv/ro_system/backups/
   ```
2. Добавьте ежедневный запуск в `03:15` ночи в системный `crontab`:
   ```bash
   echo "15 3 * * * root /srv/ro_system/stack/scripts/backup_ro_storage.sh >> /var/log/ro_backup.log 2>&1" \
     | sudo tee /etc/cron.d/ro_system_backup
   sudo chmod 644 /etc/cron.d/ro_system_backup
   ```
   *(Рекомендуется раз в неделю синхронизировать `/srv/ro_system/backups/*.tar.gz` по `rsync` на внешний ПК или сетевое хранилище лаборатории).*

3. **Процедура восстановления из резервной копии** (на новом SSD или после сбоя):
   ```bash
   mkdir -p /tmp/ro_restore
   tar -xzf /srv/ro_system/backups/ro_backup_YYYYMMDD_HHMMSS.tar.gz -C /tmp/ro_restore

   # Восстановление бакетов InfluxDB:
   sudo cp -a /tmp/ro_restore/influx_* /srv/ro_system/backups/restore_tmp
   docker exec ro_influxdb influx restore /backups/restore_tmp --full --token "${INFLUXDB_ADMIN_TOKEN}"
   sudo rm -rf /srv/ro_system/backups/restore_tmp /tmp/ro_restore
   ```

### 9.3 Диагностика типовых неполадок

| Симптом | Причина | Решение |
|---|---|---|
| Контейнер `ro_mosquitto` постоянно перезапускается (`Permission denied` в логах) | Неверный владелец каталогов на NVMe SSD или файла `passwd` | Выполните `sudo chown -R 1883:1883 /srv/ro_system/mosquitto` и `sudo chown 1883:1883 /srv/ro_system/stack/mosquitto/config/passwd` |
| ПЛК или HMI пишет в UART-лог `MQTT_EVENT_ERROR: Connection refused, not authorized (5)` | Несовпадение логина/пароля либо запрет топика LWT в `acl.conf` | Проверьте логин (`ro_plant` для ПЛК, `ro_hmi` для экрана), пересоздайте пароль через `mosquitto_passwd -b` и выполните `docker restart ro_mosquitto` |
| ПЛК не подключается к брокеру, в логе `ro_mosquitto` вообще нет попыток соединения с IP ПЛК | В NVS контроллера указан неверный IP брокера или блокирует `ufw` | Выполните `POST /api/v1/config/mqtt` с `mqtt://192.168.88.10:1883` (раздел 8.1) и проверьте `sudo ufw status` |
| `ro_mosquitto` имеет статус `unhealthy`, хотя клиенты работают | В `.env` не заполнены `MQTT_TELEGRAF_USER` / `MQTT_TELEGRAF_PASSWORD`, используемые в `healthcheck` | Укажите учётные данные пользователя `telegraf` в `.env` и выполните `docker compose up -d` |
| В InfluxDB приходят `fault` и `ok`, но отсутствуют поля `value` / `flow` / `conductivity` | Полевые приборы на шине RS-485 не отвечают, ПЛК штатно шлёт JSON `null` | Проверьте топик `ro_plant/status/diagnostics` (массив `modbus[*].online`) и питание 24 В / 230 В приборов по [альбому схем](../schematics/README.md) |
| Ошибка `401 Unauthorized` в логах `ro_telegraf` при записи в InfluxDB | В `INFLUXDB_TELEGRAF_TOKEN` указан старый или ошибочный токен (переменная `DOCKER_INFLUXDB_INIT_*` срабатывает только при **пустом** томе `/srv/ro_system/influxdb/data`) | Выпустите новый write-only токен через `influx auth create` (раздел 6.3), обновите `.env` и выполните `docker compose up -d telegraf` |

---

## 10. Сетевое обновление прошивок контроллера и экрана (OTA)

Оба узла оснащены двухслотовой таблицей разделов A/B (`ota_0` и `ota_1` по `3 МБ` в `16 МБ` Flash), предварительной проверкой аппаратного заголовка (`chip_id=0x0009` для `ESP32-S3` и `chip_id=0x0012` для `ESP32-P4`, проверка `project_name`) и автоматическим откатом загрузчика (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` с 10-секундным окном самодиагностики после рестарта).

> [!IMPORTANT]
> **Первичная прошивка ПЛК после перехода на таблицу разделов A/B (`Controller/partitions.csv`):** один раз выполните сборку и заливку по USB (`idf.py fullclean && idf.py set-target esp32s3 && idf.py build && idf.py -p PORT flash`). Все последующие обновления ПЛК и экрана выполняются полностью по сети Ethernet.
>
> **Технологическая безопасность ПЛК:** контроллер разрешает запуск OTA и откат **только в остановленном состоянии (`IDLE` или `FAULT` при `DO = 0x00`)**. В режимах `AUTO`, `WASHING` и `MANUAL` попытка OTA отклоняется с кодом `409 Conflict`.

### Способ 1. Прямая загрузка `.bin` через браузер или `curl` (HTTP Push без сервера)

- **В браузере:** откройте `http://<IP_ПЛК>/` (секция «Обновление прошивки (OTA)») или `http://<IP_ЭКРАНА>/` (встроенная веб-страница OTA панели HMI, IP-адрес отображается на вкладке «Отладка» экрана), выберите `.bin` и нажмите **«Загрузить»**.
- **Из командной строки (`curl`):**
  ```bash
  # Обновление основного контроллера ESP32-S3 (файл build/basic.bin):
  curl -i -X POST "http://192.168.88.20/api/v1/ota/upload" \
    -H "Content-Type: application/octet-stream" \
    --data-binary @Controller/build/basic.bin

  # Обновление сенсорной панели ESP32-P4 (файл build/ro_hmi.bin):
  curl -i -X POST "http://192.168.88.21/api/v1/ota/upload" \
    -H "Content-Type: application/octet-stream" \
    --data-binary @esp32p4_HMI_screen/build/ro_hmi.bin
  ```

### Способ 2. Централизованное обновление через Orange Pi 5 (MQTT + HTTP Pull `:8088`)

Контейнер `ro_ota_files` (`nginx:1.27-alpine`) раздаёт файлы из каталога `/srv/ro_system/ota/` на порту `8088` в режиме «только чтение».

1. Скопируйте собранные образы на сервер Orange Pi 5:
   ```bash
   scp Controller/build/basic.bin orangepi@192.168.88.10:/srv/ro_system/ota/basic.bin
   scp esp32p4_HMI_screen/build/ro_hmi.bin orangepi@192.168.88.10:/srv/ro_system/ota/ro_hmi.bin
   ```
2. Запустите обновление по MQTT (либо нажмите кнопки **«Обновить HMI»** / **«Обновить ПЛК»** на вкладке **«Отладка»** самого 10.1″ экрана):
   ```bash
   # Команда обновления экрана ESP32-P4:
   docker exec ro_mosquitto mosquitto_pub -h 127.0.0.1 -p 1883 \
     -u homeassistant -P 'StrongPass_HA_2026' \
     -t 'ro_hmi/command/ota' \
     -m '{"url":"http://192.168.88.10:8088/ro_hmi.bin"}' -q 1

   # Команда обновления ПЛК ESP32-S3 (установка должна находиться в режиме IDLE):
   docker exec ro_mosquitto mosquitto_pub -h 127.0.0.1 -p 1883 \
     -u homeassistant -P 'StrongPass_HA_2026' \
     -t 'ro_plant/command/ota' \
     -m '{"url":"http://192.168.88.10:8088/basic.bin"}' -q 1
   ```
3. Контроль прогресса (`0..100%`) и результата в реальном времени:
   ```bash
   docker exec ro_mosquitto mosquitto_sub -h 127.0.0.1 -p 1883 \
     -u telegraf -P 'StrongPass_Telegraf_2026' \
     -t 'ro_plant/status/ota' -t 'ro_hmi/status/ota' -v
   ```

