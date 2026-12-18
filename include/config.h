#pragma once

// ---------------------------------------------------------------------------
// WLAN
// Ist WIFI_SSID leer oder schlaegt die Verbindung fehl, startet der ESP32
// einen eigenen Access Point (AP_SSID / AP_PASS), Adresse dann 192.168.4.1
// ---------------------------------------------------------------------------
#define WIFI_SSID          ""
#define WIFI_PASS          ""
#define WIFI_CONNECT_TIMEOUT_MS 15000

#define AP_SSID            "ISDT-P30-Monitor"
#define AP_PASS            "isdt1234"      // min. 8 Zeichen

#define MDNS_HOST          "isdt-p30"      // -> http://isdt-p30.local
#define AP_CHANNEL         1

// Sendeleistung. Viele ESP32-C3-Boards (z.B. "Super Mini") haben ein schlecht
// abgestimmtes Antennendesign: bei voller Leistung kommt keine WLAN-Verbindung
// zustande. 8.5 dBm ist der bewaehrte Wert. Bei gutem Board: WIFI_POWER_19_5dBm
#define WIFI_TX_POWER      WIFI_POWER_8_5dBm
// Sendeleistung im Heimnetz-Betrieb. Hoeher = hoehere Datenrate zum Router =
// weniger Funkzeit -> mehr Zeit fuer Bluetooth (WLAN und BLE teilen ein Funkteil).
// Falls die Verbindung zum Heimnetz damit nicht klappt: WIFI_POWER_8_5dBm
#if CONFIG_IDF_TARGET_ESP32C3
#define WIFI_STA_TX_POWER  WIFI_POWER_15dBm
#else
#define WIFI_STA_TX_POWER  WIFI_POWER_19_5dBm   // klassischer ESP32: volle Leistung unproblematisch
#endif

// Bluetooth-Sendeleistung des ESP32 (ESP32-C3: bis ESP_PWR_LVL_P21 = +21 dBm).
// Hilft nur in Richtung ESP32 -> P30; der Empfang vom P30 haengt am Abstand.
#if CONFIG_IDF_TARGET_ESP32C3
#define BLE_TX_POWER       ESP_PWR_LVL_P18
#else
#define BLE_TX_POWER       ESP_PWR_LVL_P9    // klassischer ESP32: Maximum +9 dBm
#endif

// ---------------------------------------------------------------------------
// Ladegeraet-Auswahl
// Leer lassen = erstes gefundenes ISDT-Geraet (Service 0xAF00 oder
// Herstellerdaten 0xABBA/AFFA). Sonst Filter auf MAC oder Namensteil.
// ---------------------------------------------------------------------------
#define ISDT_TARGET_MAC    ""              // z.B. "aa:bb:cc:dd:ee:ff"
#define ISDT_TARGET_NAME   ""              // z.B. "P30"

// ---------------------------------------------------------------------------
// Protokoll / Polling
// ---------------------------------------------------------------------------
// 0 = Kanaele automatisch erkennen (0..ISDT_MAX_CHANNELS-1 abfragen),
// sonst feste Anzahl Kanaele
#define ISDT_CHANNELS            2       // ISDT P30: 2 Ladekanaele
#define ISDT_MAX_CHANNELS        6

#define ISDT_CMD_GAP_MS          120     // Pause zwischen zwei Befehlen
#define ISDT_RESPONSE_TIMEOUT_MS 1000    // Wartezeit auf eine Antwort
#define ISDT_BIND_TIMEOUT_MS     30000   // Zeit fuer Tastendruck beim Koppeln
#define ISDT_MAX_MISSES          8       // so viele Timeouts in Folge -> Neuverbindung
#define ISDT_SCAN_SECONDS        5

// Welche Zuordnungstabelle fuer Status/Akkutyp im Web-UI genutzt wird:
// "balance" (LiPo-Balancer wie K2/Air8 - fuer den P30 vermutlich richtig),
// "round"   (Rundzellenlader C4/A4), "camera" (NP2/LP2)
#define ISDT_ENUM_SET            "balance"
