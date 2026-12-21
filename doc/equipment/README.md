# Справочная документация на оборудование и систему управления

Инженерные справочники, распиновка, схемы питания и карты регистров Modbus RTU по всем узлам установки обратного осмоса:

1. [01_plc_waveshare_esp32s3_poe_eth_8di_8ro.md](01_plc_waveshare_esp32s3_poe_eth_8di_8ro.md) — Основной контроллер **Waveshare ESP32-S3-POE-ETH-8DI-8RO** (GPIO, DI/DO, TCA9554, W5500, RS-485, питание 24 В без PoE)
2. [02_hmi_waveshare_esp32p4_nano_10_1_dsi.md](02_hmi_waveshare_esp32p4_nano_10_1_dsi.md) — Панель оператора **Waveshare ESP32-P4-NANO + 10.1-DSI-TOUCH-A** (MIPI-DSI JD9365, MCU `0x45`, тач GT911, Ethernet IP101, аудио ES8311)
3. [03_power_supplies_meanwell_dcdc.md](03_power_supplies_meanwell_dcdc.md) — Электропитание шкафа: **Mean Well DRA-60-24** (24 В, правила клемм `DIM`, коммутатор `MyPads 5*100Mb`), **Mean Well MDR-40-5** (5 В, реле `DC OK`), DC-DC 24→5 В и линия `~230 В AC`
4. [04_modbus_ai_waveshare_8ch_sensors.md](04_modbus_ai_waveshare_8ch_sensors.md) — Модуль аналогового ввода **Waveshare Modbus RTU Analog Input 8CH** (Slave 1) и датчики 4–20 мА (`P1,P2=0..6`, `P3=0..40`, `P4=0..10 бар`, `T=0..100 °C`)
5. [05_flowmeter_urzh2km.md](05_flowmeter_urzh2km.md) — Ультразвуковой расходомер **УРЖ2КМ** (Slave 2, питание `~220 В AC`, настройка подрежимов `03/04/05`, формат float)
6. [06_conductometer_sl21_det9.md](06_conductometer_sl21_det9.md) — Промышленные кондуктометры **СЛ21-201-100Т** (`Slave 10`, 2 датчика) и **СЛ21-101-100Т** (`Slave 11`, 1 датчик; всего 3 датчика `ДЭТ9-100Т`, `9600 8N2`)
7. [07_power_meter_kws306l.md](07_power_meter_kws306l.md) — Вводной трёхфазный счётчик электроэнергии **KWS-306L** (`Slave 20`, входные показатели сети по 3 фазам `L1/L2/L3` и учёт кВт·ч, полная карта `0x000C..0x003F`)
8. [08_ro_hydraulics_pumps_membranes.md](08_ro_hydraulics_pumps_membranes.md) — Насосы **Grundfos (`CR 3-4`, `BMG 4-15`, `CRN 5-12`)**, УПП, мембраны **`BW-4040`**, трёхстадийная CIP-промывка (только насос `RO1` + дозатор `RO5`), фильтр 5 мкм, ТЭН
9. [09_server_orangepi5_control_software.md](09_server_orangepi5_control_software.md) — Сервер **Orange Pi 5**, коммутатор **`MyPads 5*100Mb`**, роутер **`MikroTik`** (`192.168.88.0/24`), стек Mosquitto + Telegraf + InfluxDB 2.7 + OTA и ESP-IDF 5.4 / LVGL 9.2
10. [10_mechanical_dimensions_enclosures.md](10_mechanical_dimensions_enclosures.md) — **Габаритные и установочные размеры для проектирования корпусов** (`10.1-DSI-TOUCH-A`, `ESP32-P4-NANO`, `Orange Pi 5`: контуры, резьбы, межцентровые сетки и вырезы портов)
