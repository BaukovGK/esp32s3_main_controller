# Сервер Orange Pi 5 и программный стек системы управления

## 1. Одноплатный сервер верхнего уровня: `Orange Pi 5`

- **Производитель:** Shenzhen Xunlong Software (Orange Pi)
- **Официальный сайт и загрузки (User Manual, образы ОС, схемы):** http://www.orangepi.org (раздел *Downloads → Orange Pi 5*)
- **Роль в системе:** Центральный узел обмена сообщениями, архивирования временных рядов телеметрии и удалённой диспетчеризации установки ОО.

### 1.1 Аппаратные характеристики `Orange Pi 5`

| Параметр | Значение |
|---|---|
| SoC (процессор) | **Rockchip RK3588S** (8 нм: 4× Cortex-A76 до 2.4 ГГц + 4× Cortex-A55 до 1.8 ГГц, NPU 6 TOPS) |
| Оперативная память | `4 / 8 / 16 / 32 ГБ` LPDDR4/4x |
| Накопители | Слот **M.2 M-Key (PCIe 2.0 ×1) под NVMe SSD** *(рекомендуется для БД InfluxDB 2.x и VM Home Assistant)* + слот MicroSD + SPI Nor Flash |
| Сеть | **Gigabit Ethernet RJ45** (100/1000 Мбит/с) — подключён к 5-портовому промышленному коммутатору на DIN-рейке **`MyPads 5*100Mb`** (питание `=24 В DC` от `DRA-60-24`), связанному с внешним роутером **`MikroTik`** (`192.168.88.1/24`, адрес сервера `192.168.88.10`) |
| Порты | 1× USB Type-C (только питание!), 1× USB Type-C (USB 3.1 / DP 1.4), 1× USB 3.0, 2× USB 2.0, HDMI 2.1, 26-pin GPIO |

### 1.2 Критические требования к электропитанию `Orange Pi 5`
- По официальному *Orange Pi 5 User Manual*, входной порт питания Type-C **НЕ поддерживает переговоры протокола USB-PD** и требует **строго фиксированного стабилизированного напряжения `5.0 В DC` с током не менее `4.0 А`**.
- В шкафу автоматизации `Orange Pi 5` запитывается от **выделенного промышленного блока питания на DIN-рейку `Mean Well MDR-40-5` (`5 В DC, 6.0 А`)**.
  - Подстроечным резистором `+V ADJ` на `MDR-40-5` рекомендуется выставить под нагрузкой **`5.10 – 5.15 В`** для компенсации падения на кабеле питания (категорически не превышать `5.25 В`!).
  - Подавать питание необходимо именно в нижний разъём **Type-C Power Supply** (рядом с 26-pin гребёнкой), а не в мультимедийный порт Type-C!

---

## 2. Серверный программный стек (Docker + VM на `Orange Pi 5`)

| Компонент | Официальная документация | Роль и конфигурация в проекте `RO_system` |
|---|---|---|
| **Eclipse Mosquitto** (Docker) | https://mosquitto.org/documentation/ | Центральный MQTT-брокер (`TCP :1883`). Принимает телеметрию, retained-конфиги `ro_plant/status/config/*`, LWT `ro_plant/availability` и `ro_hmi/availability`, маршрутизирует команды между ПЛК, HMI и Home Assistant. |
| **Telegraf** (Docker) | https://docs.influxdata.com/telegraf/ | Плагин `[[inputs.mqtt_consumer]]` подписывается на `ro_plant/status/#` и `ro_plant/alarms`, парсит JSON-сообщения и записывает метрики через `[[outputs.influxdb_v2]]` для долгосрочного статистического анализа работы мембран. |
| **InfluxDB 2.7** (Docker) | https://docs.influxdata.com/influxdb/v2/ | База данных временных рядов (TSDB) на NVMe SSD: оперативное хранение (`90 сут`, шаг `5 с`) и почасовой/посуточный архив (`ro_telemetry_1h`) давлений `P1..P4`, расходов `Q1..Q4`, объёмов `V1..V4`, проводимостей `σ1..σ3` (`-100Т`), температур, селективности, recovery и трёхфазного энергопотребления установки `KWS-306L` (`кВт·ч`). |
| **Nginx OTA Server** (Docker) | https://nginx.org/en/docs/ | Раздача бинарных прошивок ПЛК (`basic.bin`) и экрана (`ro_hmi.bin`) на порту `TCP :8088` для централизованного сетевого обновления по MQTT/HTTP Pull. |
| **Home Assistant** (опц.) | https://www.home-assistant.io/integrations/mqtt/ | Система верхнего мониторинга и удалённого управления. Контроллер автоматически регистрирует сенсоры давлений, расходов, 3 кондуктометров и 3-фазного электросчётчика через **MQTT Discovery**. |

---

## 3. Программный стек встраиваемых прошивок (Embedded Firmware Stack)

| Уровень / Библиотека | Версия в проекте | Официальная документация | Где применяется |
|---|---|---|---|
| **ESP-IDF + FreeRTOS** | **v5.4.4 LTS** *(для S3 строго 5.4.x, не 6.x)* | https://docs.espressif.com/projects/esp-idf/en/v5.4/ | Базовый SDK, RTOS, драйверы `i2c_master`, `uart`, `spi`, `esp_eth`, `nvs_flash`, `esp_timer`, `esp_http_server`, `esp_mqtt` в обоих репозиториях. |
| **espressif/esp-modbus** | v2 (`managed_components`) | https://docs.espressif.com/projects/esp-modbus/en/latest/ | Modbus RTU Master в контроллере (`modbus_poller.c`, `mb_device_check.c`). |
| **espressif/led_strip** | `^2.5.0` | https://components.espressif.com/components/espressif/led_strip | Управление статусным RGB-светодиодом `WS2812` (RMT, GPIO 38) на контроллере. |
| **LVGL + esp_lvgl_port** | **LVGL ~9.2**, `esp_lvgl_port ^2` | https://docs.lvgl.io/9.2/ | Графический интерфейс HMI `1280×800` (светлая/тёмная темы, мнемосхема с анимацией потоков, модалы датчиков/оборудования) + SDL2-симулятор для macOS/Linux (`esp32p4_HMI_screen/sim/`). |
| **waveshare/esp_lcd_jd9365_10_1** | ESP Component Registry | https://components.espressif.com/components/waveshare/esp_lcd_jd9365_10_1 | Инициализация 2-lane MIPI-DSI панели `10.1-DSI-TOUCH-A` и суб-МК `0x45` на HMI. |
| **esp_lcd_touch_gt911** | `^1.1` | https://components.espressif.com/components/espressif/esp_lcd_touch_gt911 | Драйвер ёмкостного тачскрина `GT911` (в проекте включён в режиме таймерного polling без IRQ). |
| **AsyncAPI 2.6 & OpenAPI 3.0** | `doc/api/*.yaml` | https://www.asyncapi.com/docs / https://swagger.io/specification/ | Формальные машиночитаемые контракты 20 MQTT-каналов и 18 HTTP REST endpoints контроллера. |
