// =============================================================================
// InfluxDB 2.x Task: Почасовая агрегация телеметрии установки ОО
// Из сырого бакета ro_telemetry_raw (90 дней, шаг 5 с) -> в долгосрочный
// архивный бакет ro_telemetry_1h (бессрочное хранение для статистики мембран)
// =============================================================================

option task = {
    name: "ro_hourly_downsample",
    every: 1h,
    offset: 2m,
}

numericData = from(bucket: "ro_telemetry_raw")
    |> range(start: -2h)
    |> filter(fn: (r) =>
        r._measurement == "ro_analog" or
        r._measurement == "ro_flow" or
        r._measurement == "ro_conductivity" or
        r._measurement == "ro_power" or
        r._measurement == "ro_telemetry"
    )
    |> filter(fn: (r) =>
        r._field != "fault" and
        r._field != "ok" and
        r._field != "online" and
        r._field != "relay"
    )

numericData
    |> aggregateWindow(every: 1h, fn: mean, createEmpty: false)
    |> set(key: "agg", value: "mean")
    |> to(bucket: "ro_telemetry_1h", org: "ro_plant_org")

numericData
    |> aggregateWindow(every: 1h, fn: max, createEmpty: false)
    |> set(key: "agg", value: "max")
    |> to(bucket: "ro_telemetry_1h", org: "ro_plant_org")

numericData
    |> aggregateWindow(every: 1h, fn: min, createEmpty: false)
    |> set(key: "agg", value: "min")
    |> to(bucket: "ro_telemetry_1h", org: "ro_plant_org")

// Учёт накопительных счётчиков электроэнергии (кВт·ч KWS-306L) и объёма воды (м³ УРЖ2КМ):
// - agg="last"   : показание счётчика на конец часа
// - agg="spread" : фактический расход за час (ΔкВт·ч и Δм³)
countersData = numericData
    |> filter(fn: (r) =>
        (r._measurement == "ro_power" and (
            r._field == "energy_total" or
            r._field == "ea" or
            r._field == "eb" or
            r._field == "ec"
        )) or
        (r._measurement == "ro_flow" and r._field == "volume")
    )

countersData
    |> aggregateWindow(every: 1h, fn: last, createEmpty: false)
    |> set(key: "agg", value: "last")
    |> to(bucket: "ro_telemetry_1h", org: "ro_plant_org")

countersData
    |> aggregateWindow(every: 1h, fn: spread, createEmpty: false)
    |> set(key: "agg", value: "spread")
    |> to(bucket: "ro_telemetry_1h", org: "ro_plant_org")
