# ISDT P30 Monitor (ESP32-C3)

Ein ESP32-C3 verbindet sich per Bluetooth LE mit einem ISDT-Ladegerät, fragt laufend
die Ladedaten ab und zeigt sie auf einer Webseite an (Aktualisierung jede Sekunde).

## Hardware: klassischer ESP32 empfohlen

Es gibt zwei Build-Umgebungen:

| Umgebung | Board | Flashen |
|---|---|---|
| `esp32` | klassischer ESP32 (DevKit, WROOM-32) | `pio run -e esp32 -t upload` |
| `esp32c3` | ESP32-C3 | `pio run -e esp32c3 -t upload` |

**Empfehlung: klassischer ESP32.** Beide Chips teilen ein Funkteil zwischen WLAN und Bluetooth.
Auf dem ESP32-C3 riss die BLE-Verbindung zum P30 im Heimnetz-Betrieb trotz gutem Signal
(−65 dBm) alle 10 bis 60 s ab: Es kamen nur etwa 10 Antworten pro Minute an.
Der klassische ESP32 lief am selben Platz ohne Abbruch, mit etwa 250 Antworten pro Minute.

Der ESP32 sollte nah am P30 stehen. Das BT-Signal auf der Webseite sollte besser als −80 dBm sein.

## Web-Flasher (ohne PlatformIO)

Die Firmware lässt sich direkt aus Chrome oder Edge flashen:
**https://onki69.github.io/ISDT_P30_Monitor/**

Der Flasher erkennt ESP32 und ESP32-C3 automatisch. Eine GitHub Action
([webflasher.yml](.github/workflows/webflasher.yml)) baut bei jedem Push auf `main` beide Varianten
und veröffentlicht die Seite auf GitHub Pages. Dafür muss unter
*Settings → Pages → Source* einmalig **GitHub Actions** ausgewählt sein.
Lokal baut `python tools/merge_bins.py` die gleichen Images nach `webflasher/firmware/`
(vorher `pio run -e esp32 -e esp32c3`).

## Inbetriebnahme

1. Flashen (siehe oben), danach `pio device monitor` für das Log.
2. Ohne Heimnetz startet der ESP32 einen eigenen Access Point
   **ISDT-P30-Monitor** (Passwort `isdt1234`, Adresse `http://192.168.4.1`).
3. Die **ISD-Link-App auf dem Handy schließen**: Das Ladegerät erlaubt nur eine BLE-Verbindung.
4. Beim ersten Verbinden fordert der ESP32 eine Kopplung an. Die Weboberfläche zeigt dann
   „Bitte am Ladegerät bestätigen“. Die Anfrage am Ladegerät bestätigen (bis zu 30 s Zeit).
   Die Kopplungs-ID wird im Flash gespeichert. Danach ist kein Tastendruck mehr nötig.
5. Weboberfläche: `http://isdt-p30.local` oder die IP aus dem seriellen Log.

## Heimnetz einrichten

Auf der Webseite den Bereich **WLAN / Heimnetz** aufklappen:
1. Auf **Netzwerke suchen** klicken (alternativ die SSID von Hand eingeben).
2. Ein Netz auswählen und das Passwort eingeben.
3. Auf **Speichern & verbinden** klicken. Der ESP32 startet neu und verbindet sich mit dem Heimnetz.
   Danach ist er unter `http://isdt-p30.local` oder der IP aus dem Router erreichbar.

Die Zugangsdaten liegen im Flash (NVS) und haben Vorrang vor `WIFI_SSID`/`WIFI_PASS` in `config.h`.
Ist das Heimnetz beim Start nicht erreichbar, startet der Access Point. Solange niemand mit ihm verbunden ist,
versucht der ESP32 das Heimnetz alle 5 Minuten erneut.
**Heimnetz vergessen** löscht die Daten. Danach läuft der ESP32 wieder dauerhaft als Access Point.

## Angezeigte Werte (je Kanal)

Spannung, Strom und Leistung · Fortschritt in % · geladene mAh und Wh · Ladezeit ·
Akkutyp und Zellenzahl · Soll-Strom · Ladeschlussspannung · Eingangsspannung und -strom ·
Einzelzellspannungen mit Δ · Innenwiderstand je Zelle · Fehlercode.

## Protokoll

Das Protokoll ist das reverse-engineerte BLE-Protokoll der ISDT-„Air“-Serie
([mtheli/isdt_air_ble](https://github.com/mtheli/isdt_air_ble),
[DittelHome/ISDT-Charge-Utility](https://github.com/DittelHome/ISDT-Charge-Utility)):

| Element | Wert |
|---|---|
| Service | `0xAF00` |
| `0xAF01` | Notify/Write: Polling |
| `0xAF02` | Notify/Write: Kopplung, Hardware-Info |
| Kopplung | `18 <16 Byte UUID> 00 01` → Antwort `19 00` (ok) bzw. `19 01` (Taste drücken) |
| HW-Info | `E0` → `E1 hwMaj hwMin fwMaj fwMin <8 Byte S/N>` |
| Arbeitsstatus | `13 E6 ch` → `31 E7 ch …` (mAh, mWh, Zeit, Akkutyp, Zellen, Fehler) |
| Elektrische Werte | `12 E4 ch` → `31 E5 ch …` (Ein-/Ausgang V/A, Zellspannungen) |
| Innenwiderstand | `13 FA ch` → `31 FB ch …` (0,1 mΩ je Zelle) |

Alle Werte sind Little Endian, ohne Prüfsumme. Die Kanäle werden automatisch erkannt.

## P30: gerahmtes Protokoll auf FFF0/FFF7 (am Gerät getestet)

Der P30 nutzt **nicht** den Service `0xAF00`. Er hat einen TI-CC254x-Chip mit Service `0xFFF0`,
versteht aber **denselben Befehlssatz** in einem Rahmen auf Characteristic `0xFFF7`.
Das Format ist dasselbe wie beim ISDT FD-200
([en4343/ISDT-FD-200-Remote-Controller](https://github.com/en4343/ISDT-FD-200-Remote-Controller)).
Die Firmware erkennt beide Varianten automatisch.

| | Format |
|---|---|
| Senden (write with response) | `[plen+4] AA 12 [plen] [cmd] [daten…] [chk]` |
| Empfang (Notify, 140-Byte-Puffer, Rest ist Müll) | `[plen+4] AA 21 [plen] [cmd] [daten…] [chk]` |
| Prüfsumme | `(dir + plen + cmd + Σdaten) & 0xFF` |
| Byte-Stuffing | Jedes `0xAA` nach dem Rahmenbeginn wird als `AA AA` übertragen. Das Längenbyte zählt die übertragenen Bytes. |
| Kopplung | cmd `18`, Daten = 16-Byte-UUID + `00 01` → `19 00` ok, `19 FF` abgelehnt |
| Polling | `E6`/`E4`/`FA`/`E8` mit Daten = Kanal → `E7`/`E5`/`FB`/`E9` |

Die Antwortdaten (ab dem Kanalbyte) entsprechen Byte für Byte dem Air-Format ab Index 2.
Ausnahmen beim P30:
- `E7` Offset 36: kein Fehlercode (Wert je Kanal unterschiedlich, Bedeutung unbekannt).
- `E9`: `[ch] [t1] [t2] [x]`, alles einzelne Bytes. `t1` ist die Ladertemperatur in °C. `t2` ist die Akkutemperatur in °C: Sie liegt nur bei BattGO-Akkus mit Sensorchip vor, sonst ist sie 0. BattGO wird nur von älteren P30-Firmwares unterstützt. `x` war bisher immer 30, die Bedeutung ist unklar.
- `E1`: Gerätename „P8HOST“ plus drei 4-Byte-Versionsfelder.
- `92` (Alarmton): wird nicht beantwortet.
- Der P30 hat 2 Ladekanäle (`ISDT_CHANNELS 2` in `config.h`). Er beantwortet aber auch Anfragen
  für die Kanäle 3 bis 6, und zwar mit Profildaten; diese werden nicht abgefragt.

**Verbindungsparameter:** Etwa 5 Sekunden nach dem Verbinden fordert der P30 ein
Supervision-Timeout von nur **1 s** an. Der ESP32-C3 teilt sein Funkteil zwischen WLAN und
BLE. Mit 1 s riss die Verbindung deshalb unter WLAN-Last alle paar Sekunden ab (Grund `0x208`).
Die Firmware nimmt die Anfrage mit **5 s** Timeout an. Damit ist die Verbindung stabil.

**Erstkopplung:** Den Koppelmodus am P30 starten (30 s Fenster), während der ESP32 läuft.
Die UUID wird im ESP32 (NVS) gespeichert. Danach verbindet er sich ohne Koppelmodus.
„Neu koppeln“ in der Diagnose erzeugt eine neue UUID. Danach muss der Koppelmodus wieder gestartet werden.

## Diagnose

Unten auf der Webseite gibt es den Bereich **Diagnose**:

- **Gefundene BLE-Geräte**: Mit ★ markiert = als ISDT erkannt (Service `AF00` oder
  Herstellerdaten `BAAB AFFA …`). Taucht der P30 ohne ★ auf, `ISDT_TARGET_MAC` oder
  `ISDT_TARGET_NAME` in `config.h` setzen.
- **GATT-Services**: Fehlt `af00`, meldet die Oberfläche „Unbekanntes Protokoll“.
  Die Liste zeigt dann die tatsächlichen Services und Characteristics.
- **Rohframes**: Alle gesendeten und empfangenen Bytes in Hex. Damit lassen sich
  abweichende Feldpositionen beim P30 erkennen.

Mögliche Anpassungen:
- `ISDT_ENUM_SET` in `config.h`: `balance` (LiPo-Balancer, Standard), `round` oder `camera`.
  Diese Einstellung bestimmt die Texte für Status und Akkutyp.
- `ISDT_CHANNELS`: Feste Kanalzahl statt automatischer Erkennung.

## Lizenz

MIT, siehe [LICENSE](LICENSE). Die Protokollanalyse baut auf diesen Projekten auf (beide MIT):
[mtheli/isdt_air_ble](https://github.com/mtheli/isdt_air_ble),
[DittelHome/ISDT-Charge-Utility](https://github.com/DittelHome/ISDT-Charge-Utility) und
[en4343/ISDT-FD-200-Remote-Controller](https://github.com/en4343/ISDT-FD-200-Remote-Controller).

## Dateien

- `include/config.h`: Alle Einstellungen
- `src/isdt_ble.cpp`: BLE-Task: Scan, Verbindung, Kopplung, Polling, Parser, JSON
- `src/web_ui.h`: Weboberfläche (HTML/JS, im Flash)
- `src/main.cpp`: WLAN, mDNS und Webserver (`/`, `/api/data`, `/api/debug`,
  `POST /api/reconnect`, `POST /api/rebind`)
