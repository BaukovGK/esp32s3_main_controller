# =============================================================================
# Шаблон быстрой настройки внешнего маршрутизатора MikroTik RouterOS (v7 / v6)
# для шкафа автоматизации установки обратного осмоса (RO_system)
#
# Схема сети:
#   Внешняя сеть <-> MikroTik (192.168.88.1/24) <-> [X_LAN RJ45 IP67]
#                <-> MyPads 5*100Mb DIN (24V DC):
#                      Порт 2: Orange Pi 5   (hostname: ro-server -> 192.168.88.10)
#                      Порт 3: ESP32-P4 HMI  (hostname: ro-hmi    -> 192.168.88.21)
#                      Порт 4: ESP32-S3 PLC  (hostname: ro-plant  -> 192.168.88.20)
#
# Применение в терминале MikroTik (WinBox -> New Terminal или SSH):
#   1) Если у вас уже настроена стандартная сеть MikroTik 192.168.88.0/24 (bridge),
#      выполните ТОЛЬКО Блоки 2 и 3 ниже (NTP-сервер + автопривязка IP по именам хостов).
#   2) Если роутер сброшен в чистую конфигурацию (No Default Configuration),
#      проверьте имя LAN-бриджа (bridge) и выполните Блоки 1, 2 и 3.
# =============================================================================

# --- БЛОК 1. Подсеть 192.168.88.0/24 и DHCP-сервер (только для чистого роутера) ---
:if ([:len [/ip address find where address="192.168.88.1/24"]] = 0) do={
    /ip address add address=192.168.88.1/24 interface=bridge comment="RO_system LAN"
}
:if ([:len [/ip pool find where name="ro_dhcp_pool"]] = 0) do={
    /ip pool add name=ro_dhcp_pool ranges=192.168.88.100-192.168.88.199
}
:if ([:len [/ip dhcp-server network find where address="192.168.88.0/24"]] = 0) do={
    /ip dhcp-server network add address=192.168.88.0/24 gateway=192.168.88.1 \
        dns-server=192.168.88.1 ntp-server=192.168.88.1 comment="RO_system Network"
} else={
    /ip dhcp-server network set [find where address="192.168.88.0/24"] \
        ntp-server=192.168.88.1
}

# --- БЛОК 2. Локальный NTP-сервер и локальные DNS-имена ---
# Критично для автономной работы архива InfluxDB на Orange Pi 5 при обрыве интернета!
/system clock set time-zone-name=Europe/Moscow
/system ntp client set enabled=yes
/system ntp server set enabled=yes manycast=yes
/ip dns set allow-remote-requests=yes

:onerror e in={ /ip dns static remove [find where comment~"RO_system"] } do={}
/ip dns static add name=ro-server.lan address=192.168.88.10 comment="RO_system Orange Pi 5"
/ip dns static add name=ro-plant.lan  address=192.168.88.20 comment="RO_system ESP32-S3 PLC"
/ip dns static add name=ro-hmi.lan    address=192.168.88.21 comment="RO_system ESP32-P4 HMI"

# --- БЛОК 3. Автоматическая фиксация IP по DHCP Hostname (без ручного ввода MAC!) ---
# Включите питание шкафа 24В/5В, подождите 20 секунд, затем вставьте этот блок в терминал MikroTik:
:foreach node in={
    {"host"="ro-server"; "ip"="192.168.88.10"; "label"="RO_system Orange Pi 5"};
    {"host"="ro-plant";  "ip"="192.168.88.20"; "label"="RO_system ESP32-S3 PLC"};
    {"host"="ro-hmi";    "ip"="192.168.88.21"; "label"="RO_system ESP32-P4 HMI"}
} do={
    :local h ($node->"host")
    :local targetIp ($node->"ip")
    :local lbl ($node->"label")
    :local lid [/ip dhcp-server lease find where host-name=$h]
    :if ([:len $lid] > 0) do={
        :local firstId [:pick $lid 0]
        :if ([/ip dhcp-server lease get $firstId dynamic]) do={
            /ip dhcp-server lease make-static $firstId
        }
        /ip dhcp-server lease set $firstId address=$targetIp comment=$lbl
        :put ("OK: " . $h . " привязан к статическому IP " . $targetIp)
    } else={
        :put ("ОЖИДАНИЕ: устройство с host-name=" . $h . " ещё не запросило DHCP (проверьте питание/кабель)")
    }
}
