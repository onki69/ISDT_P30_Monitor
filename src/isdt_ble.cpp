// ISDT BLE-Client fuer ESP32-C3 (NimBLE)
//
// Protokoll nach dem Reverse Engineering der ISDT "Air"-Lader:
//   https://github.com/mtheli/isdt_air_ble  (PROTOCOL.md, MIT)
//   https://github.com/DittelHome/ISDT-Charge-Utility (PROTOCOL.md, MIT)
//
// Service 0xAF00
//   0xAF01  Notify+Write  Polling / Messwerte
//   0xAF02  Notify+Write  Koppeln (Bind) / Hardware-Info
// Alle Werte Little Endian, keine Pruefsumme. Antworten auf AF01 beginnen mit 0x31.

#include "isdt_ble.h"
#include <NimBLEDevice.h>
#include <Preferences.h>
#include <stdarg.h>

// ---------------------------------------------------------------------------
// Datenmodell
// ---------------------------------------------------------------------------
struct IsdtChannel {
  bool     seen = false;
  uint32_t lastUpdateMs = 0;
  // WorkState (E7)
  bool     hasState = false;
  uint8_t  workState = 0, capacityPct = 0, batteryType = 0, cellCount = 0, linkType = 0;
  uint32_t periodMs = 0, maxOutPowerMw = 0;
  // vorzeichenbehaftet: beim Entladen liefert der Lader negative Werte
  int32_t  capacityMah = 0, energyMwh = 0, workCurrentMa = 0;
  uint16_t fullVoltageMv = 0, minInputMv = 0, errorCode = 0;
  // Electric (E5)
  bool     hasElectric = false;
  uint32_t inputMv = 0, outputMv = 0;
  int32_t  inputMa = 0, chargeMa = 0;   // vorzeichenbehaftet: beim Entladen ist chargeMa negativ
  uint8_t  numCells = 0;
  uint16_t cellMv[16] = {0};
  // Innenwiderstand (FB), Einheit 0.1 mOhm
  bool     hasIr = false;
  uint8_t  numIr = 0;
  uint16_t ir[16] = {0};
  // Temperatur (E9), Grad C
  bool     hasTemp = false;
  int16_t  tempC = 0;
  int16_t  temp2C = INT16_MIN;   // Akkutemperatur, nur bei BattGO-Akkus (sonst INT16_MIN)
  int16_t  e9Byte3 = INT16_MIN;  // drittes Byte, bisher immer 30 - vermutlich Einstellung
};

struct IsdtState {
  char     state[24] = "start";
  char     name[32] = "";
  char     addr[20] = "";
  char     modelId[12] = "";
  char     serial[24] = "";
  char     hw[8] = "";
  char     fw[8] = "";
  int      rssi = 0;
  uint16_t mtu = 0;
  int8_t   alarmTone = -1;
  bool     protocolOk = false;
  uint32_t connectedSinceMs = 0;
  uint32_t lastRxMs = 0;
  uint32_t frames = 0, timeouts = 0;
  IsdtChannel ch[ISDT_MAX_CHANNELS];
};

struct ScanEntry {
  char addr[20];
  char name[32];
  char mfg[40];
  int  rssi;
  bool isdt;
  uint32_t lastSeenMs;
};

struct RxFrame {
  uint8_t  src;      // 1 = AF01, 2 = AF02
  uint16_t len;
  uint8_t  data[244];
};

// ---------------------------------------------------------------------------
// Globale Zustaende (gMutex schuetzt gState, Logs, Scan-Liste, Services)
// ---------------------------------------------------------------------------
static SemaphoreHandle_t gMutex;
static QueueHandle_t     gRxQueue;
static IsdtState         gState;

static const int LOG_LINES = 60, LOG_LEN = 220;
static char gLog[LOG_LINES][LOG_LEN];
static int  gLogHead = 0, gLogCount = 0;

static const int RAW_LINES = 24, RAW_LEN = 200;
static char gRaw[RAW_LINES][RAW_LEN];
static int  gRawHead = 0, gRawCount = 0;

static const int SCAN_MAX = 16;
static ScanEntry gScan[SCAN_MAX];
static int gScanCount = 0;

static String gServices;   // GATT-Struktur des verbundenen Geraets

static volatile bool gReqReconnect = false;
static volatile bool gReqRebind = false;

// Scan-Ergebnis (nur im BLE-Task bzw. NimBLE-Callback benutzt)
static volatile bool gFound = false;
static NimBLEAddress gFoundAddr;
static char gFoundName[32];
static char gFoundModel[12];
static int  gFoundRssi;

static NimBLEUUID UUID_SVC((uint16_t)0xAF00);
static NimBLEUUID UUID_AF01((uint16_t)0xAF01);
static NimBLEUUID UUID_AF02((uint16_t)0xAF02);
static NimBLEUUID UUID_FFF0((uint16_t)0xFFF0);
static NimBLEUUID UUID_FFF6((uint16_t)0xFFF6);
static NimBLEUUID UUID_FFF7((uint16_t)0xFFF7);

// Zwei Transportvarianten desselben Befehlssatzes:
//  PROTO_AIR    Service AF00: rohe Befehle auf AF01/AF02 (C4 Air, K2 Air, ...)
//  PROTO_FRAMED Service FFF0: Rahmen auf FFF7 (P30, FD-200, ...)
//               TX: [plen+4] AA 12 [plen] [cmd] [daten] [chk]
//               RX: [plen+4] AA 21 [plen] [cmd] [daten] [chk]
//               chk = Summe(dir, plen, cmd, daten) & 0xFF
enum Proto { PROTO_AIR, PROTO_FRAMED };
static Proto gProto = PROTO_AIR;
static NimBLERemoteCharacteristic* gAf01 = nullptr;
static NimBLERemoteCharacteristic* gAf02 = nullptr;
static NimBLERemoteCharacteristic* gFff7 = nullptr;

static uint8_t gBindUuid[16];
static int     gBindVariant = 0;          // Index in BIND_SUFFIX (gerahmtes Protokoll)
static bool    gBindVariantFixed = false; // akzeptierte Variante bekannt (NVS "bindvar")

#define LOCK()   xSemaphoreTake(gMutex, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(gMutex)

// ---------------------------------------------------------------------------
// Hilfsfunktionen
// ---------------------------------------------------------------------------
static inline uint16_t rd16(const uint8_t* p) { return p[0] | (p[1] << 8); }
static inline uint32_t rd32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void toHex(const uint8_t* d, size_t n, char* out, size_t outLen, bool spaced = true) {
  static const char H[] = "0123456789ABCDEF";
  size_t pos = 0;
  for (size_t i = 0; i < n; i++) {
    size_t need = (spaced && i) ? 3 : 2;
    if (pos + need >= outLen) break;
    if (spaced && i) out[pos++] = ' ';
    out[pos++] = H[d[i] >> 4];
    out[pos++] = H[d[i] & 0x0F];
  }
  out[pos] = 0;
}

static void logf(const char* fmt, ...) {
  char buf[LOG_LEN];
  int n = snprintf(buf, sizeof(buf), "%7lu ", (unsigned long)(millis() / 1000));
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
  va_end(ap);
  Serial.println(buf);
  LOCK();
  strlcpy(gLog[gLogHead], buf, LOG_LEN);
  gLogHead = (gLogHead + 1) % LOG_LINES;
  if (gLogCount < LOG_LINES) gLogCount++;
  UNLOCK();
}

static void logRaw(const char* dir, const char* tag, const uint8_t* d, size_t n) {
  char hex[RAW_LEN - 24];
  toHex(d, n, hex, sizeof(hex));
  LOCK();
  snprintf(gRaw[gRawHead], RAW_LEN, "%s %s [%u] %s", dir, tag, (unsigned)n, hex);
  Serial.printf("%7lu %s\n", (unsigned long)(millis() / 1000), gRaw[gRawHead]);
  gRawHead = (gRawHead + 1) % RAW_LINES;
  if (gRawCount < RAW_LINES) gRawCount++;
  UNLOCK();
}

static void setState(const char* s) {
  LOCK();
  bool changed = strcmp(gState.state, s) != 0;
  strlcpy(gState.state, s, sizeof(gState.state));
  UNLOCK();
  if (changed) logf("Status: %s", s);
}

static String jsonEsc(const char* s) {
  String o;
  for (; *s; s++) {
    char c = *s;
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
    else o += c;
  }
  return o;
}

// ---------------------------------------------------------------------------
// Bind-UUID (in NVS gespeichert, damit nur beim ersten Mal die Taste am
// Ladegeraet gedrueckt werden muss)
// ---------------------------------------------------------------------------
static void loadBindUuid(bool forceNew) {
  Preferences p;
  p.begin("isdt", false);
  if (forceNew || p.getBytes("uuid", gBindUuid, 16) != 16) {
    esp_fill_random(gBindUuid, 16);
    gBindUuid[6] = (gBindUuid[6] & 0x0F) | 0x40;   // UUID v4
    gBindUuid[8] = (gBindUuid[8] & 0x3F) | 0x80;
    p.putBytes("uuid", gBindUuid, 16);
    p.remove("bindvar");
    logf("Neue Bind-UUID erzeugt");
  }
  if (p.isKey("bindvar")) {
    gBindVariant = p.getUChar("bindvar", 0);
    gBindVariantFixed = true;
  } else {
    gBindVariantFixed = false;
  }
  p.end();
}

// ---------------------------------------------------------------------------
// Scan
// ---------------------------------------------------------------------------
static bool matchesTarget(NimBLEAdvertisedDevice* d) {
  if (strlen(ISDT_TARGET_MAC) && strcasecmp(d->getAddress().toString().c_str(), ISDT_TARGET_MAC) != 0) return false;
  if (strlen(ISDT_TARGET_NAME) && strstr(d->getName().c_str(), ISDT_TARGET_NAME) == nullptr) return false;
  return true;
}

class ScanCallbacks : public NimBLEAdvertisedDeviceCallbacks {
  void onResult(NimBLEAdvertisedDevice* d) override {
    bool isdt = d->isAdvertisingService(UUID_SVC);
    char model[12] = "";
    char mfgHex[40] = "";
    std::string name = d->getName();

    if (d->haveManufacturerData()) {
      std::string m = d->getManufacturerData();
      const uint8_t* b = (const uint8_t*)m.data();
      toHex(b, m.size() > 18 ? 18 : m.size(), mfgHex, sizeof(mfgHex), 0);
      // Company-ID 0xABBA (LE: BA AB), danach AF FA, 4 Byte Modell-ID, optional Name
      if (m.size() >= 4 && b[0] == 0xBA && b[1] == 0xAB && b[2] == 0xAF && b[3] == 0xFA) {
        isdt = true;
        if (m.size() >= 8) toHex(b + 4, 4, model, sizeof(model), 0);
        if (name.empty() && m.size() > 8) {
          for (size_t i = 8; i < m.size() && b[i] && isprint(b[i]); i++) name += (char)b[i];
        }
      }
    }
    // Geraete wie der P30 werben evtl. ohne AF00/Herstellerdaten, heissen aber "ISDT..."
    if (strncasecmp(name.c_str(), "ISDT", 4) == 0) isdt = true;
    // Explizit konfiguriertes Ziel gilt auch ohne ISDT-Kennung
    bool explicitTarget = (strlen(ISDT_TARGET_MAC) || strlen(ISDT_TARGET_NAME)) && matchesTarget(d);

    // Scan-Liste fuer die Diagnose-Seite
    std::string addr = d->getAddress().toString();
    LOCK();
    int idx = -1;
    for (int i = 0; i < gScanCount; i++) if (strcmp(gScan[i].addr, addr.c_str()) == 0) { idx = i; break; }
    if (idx < 0) {
      if (gScanCount < SCAN_MAX) idx = gScanCount++;
      else {  // aeltesten Eintrag ersetzen
        idx = 0;
        for (int i = 1; i < SCAN_MAX; i++) if (gScan[i].lastSeenMs < gScan[idx].lastSeenMs) idx = i;
      }
    }
    ScanEntry& e = gScan[idx];
    strlcpy(e.addr, addr.c_str(), sizeof(e.addr));
    strlcpy(e.name, name.c_str(), sizeof(e.name));
    strlcpy(e.mfg, mfgHex, sizeof(e.mfg));
    e.rssi = d->getRSSI();
    e.isdt = isdt;
    e.lastSeenMs = millis();
    UNLOCK();

    if (!gFound && ((isdt && matchesTarget(d)) || explicitTarget)) {
      gFoundAddr = d->getAddress();
      strlcpy(gFoundName, name.c_str(), sizeof(gFoundName));
      strlcpy(gFoundModel, model, sizeof(gFoundModel));
      gFoundRssi = d->getRSSI();
      gFound = true;
      NimBLEDevice::getScan()->stop();
    }
  }
};

// ---------------------------------------------------------------------------
// Empfang
// ---------------------------------------------------------------------------
static void notifyCb(NimBLERemoteCharacteristic* chr, uint8_t* data, size_t len, bool) {
  RxFrame f;
  f.src = chr->getUUID() == UUID_AF02 ? 2 : 1;
  f.len = len > sizeof(f.data) ? sizeof(f.data) : len;
  memcpy(f.data, data, f.len);
  xQueueSend(gRxQueue, &f, 0);
}

static volatile bool gConnected = false;

// Der P30 fordert ein Supervision-Timeout von nur 1 s an. Da sich WLAN und BLE beim
// C3 ein Funkteil teilen, reisst die Verbindung damit unter WLAN-Last ab (Grund 0x208).
// Daher wird die Anfrage mit laengerem Timeout angenommen; falls das Geraet sein
// Timeout dennoch durchsetzt, korrigiert der BLE-Task es nachtraeglich.
static const uint16_t MIN_SUPERVISION_TIMEOUT = 300;   // x10 ms
static const uint16_t FIX_SUPERVISION_TIMEOUT = 500;   // 5 s
static volatile bool  gNeedParamFix = false;

class ClientCallbacks : public NimBLEClientCallbacks {
  void onConnect(NimBLEClient*) override { gConnected = true; }
  void onDisconnect(NimBLEClient*) override { gConnected = false; }
  bool onConnParamsUpdateRequest(NimBLEClient*, const ble_gap_upd_params* p) override {
    logf("Parameter-Anfrage vom Geraet: Intervall %u-%u (x1.25 ms), Latenz %u, Timeout %u (x10 ms)",
         p->itvl_min, p->itvl_max, p->latency, p->supervision_timeout);
    // Bei L2CAP-Anfragen (TI CC254x) uebernimmt NimBLE genau diese Struktur
    // (ble_l2cap_sig -> ble_gap_update_params); sie ist dort nicht const.
    if (p->supervision_timeout < MIN_SUPERVISION_TIMEOUT) {
      const_cast<ble_gap_upd_params*>(p)->supervision_timeout = FIX_SUPERVISION_TIMEOUT;
      logf("-> angenommen mit Timeout %u", FIX_SUPERVISION_TIMEOUT);
    }
    return true;
  }
};

// GAP-Ereignisse direkt vom NimBLE-Host mitlesen (Trennungsgrund, Parameter-Updates)
static struct ble_gap_event_listener gGapListener;
static int gapListenerCb(struct ble_gap_event* ev, void*) {
  switch (ev->type) {
    case BLE_GAP_EVENT_DISCONNECT: {
      int r = ev->disconnect.reason;
      const char* txt = r == 0x208 ? "Supervision-Timeout (Funkverbindung abgerissen)"
                      : r == 0x213 ? "vom Ladegeraet beendet"
                      : r == 0x216 ? "vom ESP32 beendet"
                      : r == 0x23E ? "Verbindungsaufbau gescheitert"
                      : r == 0x23B ? "Parameter nicht akzeptiert"
                      : "";
      logf("BLE getrennt, Grund 0x%03X %s", r, txt);
      break;
    }
    case BLE_GAP_EVENT_CONN_UPDATE: {
      struct ble_gap_conn_desc d;
      if (ble_gap_conn_find(ev->conn_update.conn_handle, &d) == 0) {
        logf("Verbindungsparameter: Status %d, Intervall %u, Latenz %u, Timeout %u",
             ev->conn_update.status, d.conn_itvl, d.conn_latency, d.supervision_timeout);
        if (d.supervision_timeout < MIN_SUPERVISION_TIMEOUT) gNeedParamFix = true;
      } else
        logf("Verbindungsparameter-Update: Status %d", ev->conn_update.status);
      break;
    }
    default:
      break;
  }
  return 0;
}

// Antwort parsen und in gState ablegen. Gibt Befehlsbyte zurueck (oder 0).
static uint8_t handleFrame(const RxFrame& f, int* chOut) {
  const uint8_t* d = f.data;
  size_t n = f.len;
  *chOut = -1;
  if (gProto == PROTO_AIR) logRaw("RX", f.src == 2 ? "AF02" : "AF01", d, n);

  LOCK();
  gState.frames++;
  gState.lastRxMs = millis();
  UNLOCK();

  if (f.src == 2) {
    if (n >= 2 && d[0] == 0x19) return 0x19;   // BindResp
    if (gProto == PROTO_FRAMED && n >= 21 && d[0] == 0xE1) {
      // P30: [E1] "P8HOST\0\0" v1(4) v2(4) v3(4) ... (Bedeutung der Versionen vermutet)
      LOCK();
      size_t k = 0;
      for (; k < 8 && d[1 + k] >= 0x20 && d[1 + k] < 0x7F; k++) gState.serial[k] = d[1 + k];
      gState.serial[k] = 0;
      snprintf(gState.hw, sizeof(gState.hw), "%u.%u.%u", d[9], d[10] * 256 + d[11], d[12]);
      snprintf(gState.fw, sizeof(gState.fw), "%u.%u.%u", d[17], d[18] * 256 + d[19], d[20]);
      UNLOCK();
      return 0xE1;
    }
    size_t o = (n > 0 && d[0] == 0x31) ? 1 : 0;
    if (n >= o + 13 && d[o] == 0xE1) {         // HardwareInfoResp
      LOCK();
      snprintf(gState.hw, sizeof(gState.hw), "%u.%u", d[o + 1], d[o + 2]);
      snprintf(gState.fw, sizeof(gState.fw), "%u.%u", d[o + 3], d[o + 4]);
      const uint8_t* s = d + o + 5;
      bool all0 = true, allF = true, ascii = true;
      for (int i = 0; i < 8; i++) {
        all0 &= s[i] == 0; allF &= s[i] == 0xFF; ascii &= (s[i] >= 0x20 && s[i] < 0x7F);
      }
      if (all0 || allF) gState.serial[0] = 0;
      else if (ascii) { memcpy(gState.serial, s, 8); gState.serial[8] = 0; }
      else {
        uint8_t be[8];
        for (int i = 0; i < 8; i++) be[i] = s[7 - i];
        toHex(be, 8, gState.serial, sizeof(gState.serial), 0);
      }
      UNLOCK();
      return 0xE1;
    }
    return 0;
  }

  if (n < 2 || d[0] != 0x31) return 0;
  uint8_t cmd = d[1];

  if (cmd == 0x93 && n >= 3) {
    LOCK(); gState.alarmTone = d[2] ? 1 : 0; UNLOCK();
    return cmd;
  }
  if (n < 3) return 0;
  int ch = d[2];
  *chOut = ch;
  if (ch >= ISDT_MAX_CHANNELS) return cmd;   // z.B. A8-Air-Sammelpaket: nicht unterstuetzt

  LOCK();
  IsdtChannel& c = gState.ch[ch];
  bool ok = false;
  switch (cmd) {
    case 0xE7:   // WorkState
      if (n >= 17) {   // Felder nur uebernehmen, soweit vorhanden
        c.workState     = d[3];
        c.capacityPct   = d[4];
        c.capacityMah   = (int32_t)rd32(d + 5);
        c.energyMwh     = (int32_t)rd32(d + 9);
        c.periodMs      = rd32(d + 13);
        if (n >= 20) { c.batteryType = d[17]; c.cellCount = d[18]; c.linkType = d[19]; }
        if (n >= 22) c.fullVoltageMv = rd16(d + 20);
        if (n >= 26) c.workCurrentMa = (int32_t)rd32(d + 22);
        if (n >= 32) c.minInputMv    = rd16(d + 30);
        if (n >= 36) c.maxOutPowerMw = rd32(d + 32);
        // Beim P30 steht hier etwas anderes (je Kanal 07, AC, 09 ...), kein Fehlercode
        if (n >= 38 && gProto == PROTO_AIR) c.errorCode = rd16(d + 36);
        c.hasState = ok = true;
      }
      break;
    case 0xE5:   // Electric
      if (n > 35) {            // langes Format: 32-Bit-Werte, bis 16 Zellen
        c.inputMv  = rd32(d + 3);
        c.inputMa  = (int32_t)rd32(d + 7);
        c.outputMv = rd32(d + 11);
        c.chargeMa = (int32_t)rd32(d + 15);
        c.numCells = min<size_t>(16, (n - 19) / 2);
        for (int i = 0; i < c.numCells; i++) c.cellMv[i] = rd16(d + 19 + 2 * i);
        c.hasElectric = ok = true;
      } else if (n >= 15) {    // kurzes Format: bis 8 Zellen
        c.inputMv  = rd16(d + 3);
        c.inputMa  = (int32_t)rd32(d + 5);
        c.outputMv = rd16(d + 9);
        c.chargeMa = (int32_t)rd32(d + 11);
        c.numCells = min<size_t>(8, (n - 15) / 2);
        for (int i = 0; i < c.numCells; i++) c.cellMv[i] = rd16(d + 15 + 2 * i);
        c.hasElectric = ok = true;
      }
      break;
    case 0xE9:   // Temperatur (gerahmtes Protokoll, wie FD-200)
      // P30: [ch] [Lader u8] [Akku u8, nur BattGO, 0 = kein Wert] [u8, bisher immer 30]
      if (n >= 5) {
        // Einzelne Bytes, KEIN int16: z.B. 19 1C 1E = 25 / 28 / 30 Grad C
        c.tempC   = d[3];
        c.temp2C  = d[4] ? d[4] : INT16_MIN;
        c.e9Byte3 = n >= 6 ? d[5] : INT16_MIN;
        c.hasTemp = ok = true;
      }
      break;
    case 0xFB:   // Innenwiderstand
      c.numIr = min<size_t>(16, (n - 3) / 2);
      for (int i = 0; i < c.numIr; i++) c.ir[i] = rd16(d + 3 + 2 * i);
      c.hasIr = ok = true;
      break;
  }
  if (ok) { c.seen = true; c.lastUpdateMs = millis(); }
  UNLOCK();
  return cmd;
}

// Wartet auf eine bestimmte Antwort, verarbeitet dabei alle eintreffenden Frames.
// ch < 0 = beliebiger Kanal. outFrame erhaelt den passenden Frame (optional).
static bool waitFor(uint8_t src, uint8_t cmd, int ch, uint32_t timeoutMs, RxFrame* outFrame = nullptr) {
  uint32_t start = millis();
  RxFrame f;
  while (true) {
    uint32_t el = millis() - start;
    if (el >= timeoutMs || !gConnected) return false;
    uint32_t slice = min<uint32_t>(timeoutMs - el, 200);   // Trennung schnell bemerken
    if (xQueueReceive(gRxQueue, &f, pdMS_TO_TICKS(slice)) != pdTRUE) continue;
    int fch;
    uint8_t c = handleFrame(f, &fch);
    if (f.src == src && c == cmd && (ch < 0 || fch == ch)) {
      if (outFrame) *outFrame = f;
      return true;
    }
  }
}

static void drainQueue() {
  RxFrame f;
  int ch;
  while (xQueueReceive(gRxQueue, &f, 0) == pdTRUE) handleFrame(f, &ch);
}

// ---------------------------------------------------------------------------
// Gerahmtes Protokoll (FFF7): Reassemblierung im NimBLE-Task, Umwandlung ins
// Air-Format ([31][cmd][daten] bzw. [cmd][daten] fuer 19/E1), damit
// handleFrame() fuer beide Varianten gilt.
// ---------------------------------------------------------------------------
static uint8_t gFrBuf[200];
static size_t  gFrLen = 0, gFrNeed = 0;
static bool    gFrCountPrefix = false;
static bool    gFrPrevAA = false;   // Byte-Stuffing: 0xAA in den Daten wird als AA AA gesendet

static void pushFramed(const uint8_t* fr, size_t n) {   // fr = AA 21 plen cmd daten chk
  uint8_t sum = 0;
  for (size_t i = 1; i < n - 1; i++) sum += fr[i];
  if (sum != fr[n - 1]) { logf("Pruefsumme falsch (cmd %02X)", fr[3]); return; }
  uint8_t cmd = fr[3];
  size_t dlen = fr[2] ? fr[2] - 1 : 0;
  RxFrame f;
  size_t o = 0;
  if (cmd == 0x19 || cmd == 0xE1) f.src = 2;
  else { f.src = 1; f.data[o++] = 0x31; }
  f.data[o++] = cmd;
  dlen = min(dlen, sizeof(f.data) - o);
  memcpy(f.data + o, fr + 4, dlen);
  f.len = o + dlen;
  xQueueSend(gRxQueue, &f, 0);
}

static void framedNotifyCb(NimBLERemoteCharacteristic*, uint8_t* d, size_t n, bool) {
  // Der P30 sendet immer seinen ganzen 140-Byte-Puffer; nur [len] + len Bytes sind gueltig
  size_t logLen = (n > 1 && d[0] + 1u < n) ? d[0] + 1u : n;
  logRaw("RX", "FFF7", d, logLen);
  const uint8_t* p = d;
  size_t cl = n;
  bool start = false;
  if (n >= 3 && d[0] == 0xAA && d[1] == 0x21) {                 // ohne Laengenbyte
    start = true; gFrCountPrefix = false;
  } else if (n >= 4 && d[1] == 0xAA && d[2] == 0x21) {          // [len] AA 21 ...
    start = true; gFrCountPrefix = true;
    p = d + 1; cl = min<size_t>(d[0], n - 1);
  } else if (gFrNeed && gFrCountPrefix && n >= 2) {             // Fortsetzung mit Laengenbyte
    p = d + 1; cl = min<size_t>(d[0], n - 1);
  } else if (!gFrNeed) {
    return;                                                      // fremdes Fragment
  }
  if (start) {
    gFrNeed = sizeof(gFrBuf);   // echte Laenge steht fest, sobald plen entstufft vorliegt
    gFrLen = 0;
    gFrPrevAA = false;
  }
  // Byte-Stuffing entfernen: auf ein 0xAA folgendes zweites 0xAA verwerfen
  for (size_t i = 0; i < cl && gFrLen < gFrNeed; i++) {
    uint8_t b = p[i];
    if (b == 0xAA && gFrPrevAA) { gFrPrevAA = false; continue; }
    gFrPrevAA = (b == 0xAA);
    gFrBuf[gFrLen++] = b;
    if (gFrLen == 3) {                                            // AA 21 plen
      gFrNeed = gFrBuf[2] + 4;                                    // + cmd/daten (plen) + chk
      if (gFrNeed > sizeof(gFrBuf)) { gFrNeed = 0; return; }
    }
  }
  if (gFrLen >= 3 && gFrLen >= gFrNeed) { gFrNeed = 0; pushFramed(gFrBuf, gFrLen); }
}

// Befehl senden. data = Nutzdaten nach dem Befehlsbyte (z.B. Kanal, Bind-UUID).
static bool sendCmd(uint8_t cmd, const uint8_t* data, uint8_t dlen) {
  uint8_t buf[48];
  size_t n = 0;
  if (gProto == PROTO_FRAMED) {
    uint8_t plen = dlen + 1;
    uint8_t sum = 0x12 + plen + cmd;
    for (uint8_t i = 0; i < dlen; i++) sum += data[i];
    // Rahmen ab dir mit Byte-Stuffing (0xAA -> AA AA); Laengenbyte zaehlt die gesendeten Bytes
    n = 2;
    buf[1] = 0xAA;
    auto put = [&](uint8_t b) { buf[n++] = b; if (b == 0xAA) buf[n++] = 0xAA; };
    put(0x12);
    put(plen);
    put(cmd);
    for (uint8_t i = 0; i < dlen; i++) put(data[i]);
    put(sum);
    buf[0] = n - 1;
    logRaw("TX", "FFF7", buf, n);
    return gFff7->writeValue(buf, n, true);
  }
  // Air: Bind und HW-Info auf AF02 ohne Praefix, Polling auf AF01 mit Praefix 12/13
  bool toAf02 = (cmd == 0x18 || cmd == 0xE0);
  if (!toAf02) buf[n++] = (cmd == 0xE4 || cmd == 0x92) ? 0x12 : 0x13;
  buf[n++] = cmd;
  memcpy(buf + n, data, dlen);
  n += dlen;
  if (cmd == 0x18) { buf[n++] = 0x00; buf[n++] = 0x01; }   // Air-Bind-Anhang
  logRaw("TX", toAf02 ? "AF02" : "AF01", buf, n);
  return (toAf02 ? gAf02 : gAf01)->writeValue(buf, n, false);
}

// ---------------------------------------------------------------------------
// Sitzung mit einem Ladegeraet
// ---------------------------------------------------------------------------
static void enumerateServices(NimBLEClient* c) {
  String s;
  auto* svcs = c->getServices(true);
  for (auto* svc : *svcs) {
    s += "S " + String(svc->getUUID().toString().c_str()) + "\n";
    auto* chrs = svc->getCharacteristics(true);
    for (auto* ch : *chrs) {
      s += "  C " + String(ch->getUUID().toString().c_str()) + " [";
      if (ch->canRead()) s += "R";
      if (ch->canWrite()) s += "W";
      if (ch->canWriteNoResponse()) s += "w";
      if (ch->canNotify()) s += "N";
      if (ch->canIndicate()) s += "I";
      s += "]\n";
    }
  }
  LOCK(); gServices = s; UNLOCK();
  Serial.print("GATT:\n" + s);
}

// Analyse-Modus fuer unbekannte Protokolle: alles lesen und alle Notifications mitschreiben
static void sniffCb(NimBLERemoteCharacteristic* chr, uint8_t* data, size_t len, bool isNotify) {
  char hex[180];
  toHex(data, len, hex, sizeof(hex));
  logf("%s %s [%u] %s", isNotify ? "N" : "I", chr->getUUID().toString().c_str(), (unsigned)len, hex);
}

static void sniffDevice(NimBLEClient* c, uint32_t durationMs) {
  setState("sniffing");
  auto* svcs = c->getServices(false);
  for (auto* svc : *svcs) {
    auto* chrs = svc->getCharacteristics(false);
    for (auto* ch : *chrs) {
      if (ch->canRead()) {
        std::string v = ch->readValue();
        char hex[120], asc[48];
        toHex((const uint8_t*)v.data(), v.size(), hex, sizeof(hex));
        size_t k = 0;
        for (size_t i = 0; i < v.size() && k < sizeof(asc) - 1; i++) asc[k++] = isprint((uint8_t)v[i]) ? v[i] : '.';
        asc[k] = 0;
        logf("R %s [%u] %s |%s|", ch->getUUID().toString().c_str(), (unsigned)v.size(), hex, asc);
      }
      if (ch->canNotify()) {
        bool ok = ch->subscribe(true, sniffCb);
        logf("Subscribe Notify %s: %s", ch->getUUID().toString().c_str(), ok ? "ok" : "FEHLER");
      } else if (ch->canIndicate()) {
        bool ok = ch->subscribe(false, sniffCb);
        logf("Subscribe Indicate %s: %s", ch->getUUID().toString().c_str(), ok ? "ok" : "FEHLER");
      }
    }
  }
  uint32_t start = millis();
  while (c->isConnected() && millis() - start < durationMs) vTaskDelay(pdMS_TO_TICKS(100));
  logf("Analyse beendet (%s)", c->isConnected() ? "Zeit abgelaufen" : "Geraet hat getrennt");
}

// Varianten der Bind-Anfrage fuer das gerahmte Protokoll. Der FD-200-Mitschnitt
// enthielt nur die 16-Byte-UUID (Pruefung einer bereits gekoppelten ID); die
// Air-Serie haengt "00 01" an (Kopplung anfordern). Pro Verbindung wird eine
// Variante probiert, bis das Geraet mit 0 (ok) oder 1 (bestaetigen) antwortet.
static const uint8_t BIND_SUFFIX[][3] = {   // [Laenge, Byte1, Byte2]
  {2, 0x00, 0x01},
  {1, 0x01, 0x00},
  {2, 0x01, 0x00},
  {2, 0x01, 0x01},
  {0, 0x00, 0x00},
};
static const int BIND_VARIANTS = sizeof(BIND_SUFFIX) / sizeof(BIND_SUFFIX[0]);

// Eine Bind-Anfrage senden und auf das Ergebnis warten.
// Rueckgabe: 0 = gekoppelt, 1 = Geraet wartet auf Bestaetigung (danach folgt 0),
// 0xFF = abgelehnt, -1 = keine Antwort
static int bindOnce(NimBLEClient* client, int variant, uint32_t timeoutMs) {
  if (gProto == PROTO_FRAMED) {
    const uint8_t* sfx = BIND_SUFFIX[variant];
    uint8_t req[18];
    memcpy(req, gBindUuid, 16);
    memcpy(req + 16, sfx + 1, sfx[0]);
    logf("Bind-Variante %d (UUID + %u Byte)", variant, sfx[0]);
    sendCmd(0x18, req, 16 + sfx[0]);
  } else {
    sendCmd(0x18, gBindUuid, 16);   // Air: sendCmd haengt 00 01 selbst an
  }
  RxFrame f;
  if (!waitFor(2, 0x19, -1, timeoutMs, &f)) return -1;
  int st = f.len > 1 ? f.data[1] : 0xFF;
  logf("Bind-Antwort: Status %d", st);
  return st;
}

static bool doBind(NimBLEClient* client) {
  setState("binding");
  int st = -1;
  if (gProto == PROTO_FRAMED && !gBindVariantFixed) {
    // Alle Varianten in derselben Verbindung durchprobieren (Koppelfenster am P30 nur 30 s)
    for (int v = 0; v < BIND_VARIANTS && client->isConnected(); v++) {
      st = bindOnce(client, v, 1500);
      if (st == 0 || st == 1) {
        gBindVariant = v;
        gBindVariantFixed = true;
        Preferences p;
        p.begin("isdt", false);
        p.putUChar("bindvar", (uint8_t)v);
        p.end();
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(150));
    }
  } else {
    st = bindOnce(client, gBindVariant, 3000);
  }

  // Status 1: Geraet wartet auf Bestaetigung, Endergebnis kommt spaeter
  uint32_t start = millis();
  RxFrame f;
  while (st == 1 && client->isConnected() && millis() - start < ISDT_BIND_TIMEOUT_MS) {
    setState("press_button");
    if (!waitFor(2, 0x19, -1, ISDT_BIND_TIMEOUT_MS - (millis() - start), &f)) break;
    st = f.len > 1 ? f.data[1] : 0xFF;
    logf("Bind-Antwort: Status %d", st);
  }
  if (st == 0) { logf("Koppeln erfolgreich"); return true; }
  logf(st == 0xFF ? "Kopplung abgelehnt - Koppelmodus am Ladegeraet starten"
                  : "Koppeln fehlgeschlagen/Timeout");
  return false;
}

static void runSession(NimBLEClient* client) {
  setState("connecting");
  logf("Verbinde mit %s (%s) Modell %s, BLE-RSSI %d dBm", gFoundAddr.toString().c_str(), gFoundName,
       gFoundModel, gFoundRssi);
  {
    char mfg[40] = "";
    std::string a = gFoundAddr.toString();
    LOCK();
    for (int i = 0; i < gScanCount; i++)
      if (strcmp(gScan[i].addr, a.c_str()) == 0) strlcpy(mfg, gScan[i].mfg, sizeof(mfg));
    UNLOCK();
    logf("Herstellerdaten (Advertising): %s", mfg[0] ? mfg : "-");
  }
  gNeedParamFix = false;
  if (!client->connect(gFoundAddr)) {
    logf("Verbindung fehlgeschlagen");
    return;
  }
  LOCK();
  {
    // Bei Neuverbindung zum selben Geraet die letzten Messwerte behalten, damit die
    // Webseite waehrend der kurzen Unterbrechung nicht leer ist (Alter wird angezeigt)
    std::string addr = gFoundAddr.toString();
    bool sameDevice = strcmp(gState.addr, addr.c_str()) == 0;
    IsdtChannel* keep = sameDevice ? new IsdtChannel[ISDT_MAX_CHANNELS] : nullptr;
    if (keep) for (int i = 0; i < ISDT_MAX_CHANNELS; i++) keep[i] = gState.ch[i];
    uint32_t frames = gState.frames, timeouts = gState.timeouts;
    gState = IsdtState();
    if (keep) {
      for (int i = 0; i < ISDT_MAX_CHANNELS; i++) gState.ch[i] = keep[i];
      gState.frames = frames;
      gState.timeouts = timeouts;
      delete[] keep;
    }
  }
  strlcpy(gState.addr, gFoundAddr.toString().c_str(), sizeof(gState.addr));
  strlcpy(gState.name, gFoundName, sizeof(gState.name));
  strlcpy(gState.modelId, gFoundModel, sizeof(gState.modelId));
  gState.rssi = gFoundRssi;
  gState.mtu = client->getMTU();
  gState.connectedSinceMs = millis();
  UNLOCK();
  setState("discovering");
  logf("Verbunden, MTU %u", client->getMTU());
  vTaskDelay(pdMS_TO_TICKS(200));   // der P30 trennt nach ~6 s ohne Kopplung

  // Gezielt nur die benoetigten Services suchen (schnell); volle GATT-Liste nur im Analyse-Modus
  NimBLERemoteService* svcA = client->getService(UUID_SVC);
  NimBLERemoteService* svcF = client->getService(UUID_FFF0);
  gAf01 = svcA ? svcA->getCharacteristic(UUID_AF01) : nullptr;
  gAf02 = svcA ? svcA->getCharacteristic(UUID_AF02) : nullptr;
  gFff7 = svcF ? svcF->getCharacteristic(UUID_FFF7) : nullptr;

  if (gAf01 && gAf02) gProto = PROTO_AIR;
  else if (gFff7 && gFff7->canNotify()) gProto = PROTO_FRAMED;
  else {
    setState("unknown_protocol");
    logf("Weder AF00 noch FFF0/FFF7 gefunden - starte Analyse-Modus");
    enumerateServices(client);
    sniffDevice(client, 30000);
    if (client->isConnected()) client->disconnect();
    return;
  }
  logf("Protokoll: %s", gProto == PROTO_AIR ? "Air (AF00)" : "gerahmt (FFF0/FFF7)");
  LOCK(); gState.protocolOk = true; UNLOCK();

  xQueueReset(gRxQueue);
  gFrNeed = 0;
  if (gProto == PROTO_AIR) {
    if (!gAf01->subscribe(true, notifyCb)) logf("Subscribe AF01 fehlgeschlagen");
    vTaskDelay(pdMS_TO_TICKS(500));
    if (!gAf02->subscribe(true, notifyCb)) logf("Subscribe AF02 fehlgeschlagen");
  } else {
    if (!gFff7->subscribe(true, framedNotifyCb)) logf("Subscribe FFF7 fehlgeschlagen");
    // FFF6 nur mitprotokollieren, falls der P30 dort etwas sendet
    NimBLERemoteCharacteristic* fff6 = svcF->getCharacteristic(UUID_FFF6);
    if (fff6 && fff6->canNotify()) fff6->subscribe(true, sniffCb);
  }
  vTaskDelay(pdMS_TO_TICKS(300));

  if (!doBind(client)) logf("Versuche Polling ohne Kopplung");
  if (!client->isConnected()) return;

  sendCmd(0xE0, nullptr, 0);   // Hardware-Info
  if (!waitFor(2, 0xE1, -1, 3000)) logf("Keine Hardware-Info erhalten");
  if (gProto == PROTO_AIR) gAf02->unsubscribe();

  setState("polling");
  const int nCh = ISDT_CHANNELS > 0 ? ISDT_CHANNELS : ISDT_MAX_CHANNELS;
  bool active[ISDT_MAX_CHANNELS];
  uint8_t miss[ISDT_MAX_CHANNELS] = {0};
  for (int i = 0; i < ISDT_MAX_CHANNELS; i++) active[i] = i < nCh;
  int consecutiveMiss = 0;
  uint32_t cycle = 0;

  // Optionale Befehle (Alarmton, Innenwiderstand, Temperatur), die das Geraet nie
  // beantwortet, nach 3 Versuchen weglassen. Pflichtbefehle (E6, E4) nie.
  // cmdOk bleibt ueber Neuverbindungen erhalten: einmal beantwortet = unterstuetzt.
  uint8_t cmdFail[256] = {0};
  static bool cmdOk[256] = {false};
  auto optional = [](uint8_t cmd) { return cmd == 0x92 || cmd == 0xFA || cmd == 0xE8; };

  uint32_t lastParamFix = 0;
  auto request = [&](uint8_t cmd, int ch, uint8_t respCmd) -> bool {
    if (gNeedParamFix && (lastParamFix == 0 || millis() - lastParamFix > 10000)) {
      gNeedParamFix = false;
      lastParamFix = millis();
      // Intervall 30-50 ms, Latenz 0, Timeout 5 s
      client->updateConnParams(24, 40, 0, FIX_SUPERVISION_TIMEOUT);   // Ergebnis kommt als GAP-Ereignis
      logf("Setze Supervision-Timeout auf %u ms", FIX_SUPERVISION_TIMEOUT * 10);
    }
    if (optional(cmd) && !cmdOk[cmd] && cmdFail[cmd] >= 3) return false;
    uint8_t c = (uint8_t)ch;
    sendCmd(cmd, ch >= 0 ? &c : nullptr, ch >= 0 ? 1 : 0);
    bool ok = waitFor(1, respCmd, ch, ISDT_RESPONSE_TIMEOUT_MS);
    if (ok) { consecutiveMiss = 0; cmdOk[cmd] = true; }
    else {
      consecutiveMiss++;
      if (optional(cmd) && !cmdOk[cmd] && ++cmdFail[cmd] == 3)
        logf("Befehl %02X wird nicht beantwortet - uebersprungen", cmd);
      LOCK(); gState.timeouts++; UNLOCK();
    }
    vTaskDelay(pdMS_TO_TICKS(ISDT_CMD_GAP_MS));
    return ok;
  };

  while (client->isConnected() && !gReqReconnect && !gReqRebind) {
    uint32_t cycleStart = millis();
    request(0x92, -1, 0x93);   // Alarmton-Status

    for (int ch = 0; ch < nCh && client->isConnected(); ch++) {
      // automatisch erkannte, nicht vorhandene Kanaele nur gelegentlich erneut pruefen
      if (ISDT_CHANNELS == 0 && !active[ch] && (cycle % 20) != 0) continue;
      // leere Kanaele (kein Akku, kein Ladevorgang) seltener abfragen -> aktive schneller
      bool idle;
      LOCK();
      idle = gState.ch[ch].hasState && gState.ch[ch].workState == 0 && gState.ch[ch].outputMv == 0;
      UNLOCK();
      if (idle && (cycle % 5) != 0) continue;
      bool any = request(0xE6, ch, 0xE7);
      if (any || ISDT_CHANNELS > 0 || ch == 0) {   // Kanal ohne E6-Antwort nicht weiter abfragen
        any |= request(0xE4, ch, 0xE5);
        any |= request(0xFA, ch, 0xFB);
        if (gProto == PROTO_FRAMED) any |= request(0xE8, ch, 0xE9);
      }
      if (ISDT_CHANNELS == 0) {
        if (any) { miss[ch] = 0; active[ch] = true; }
        else if (++miss[ch] >= 2) active[ch] = false;
      }
      if (consecutiveMiss >= ISDT_MAX_MISSES) break;
    }
    if (consecutiveMiss >= ISDT_MAX_MISSES) {
      logf("%d Timeouts in Folge - Neuverbindung", consecutiveMiss);
      break;
    }
    // Werte unter -100 dBm sind Fehlmessungen (Funkteil gerade beim WLAN) -> verwerfen
    int rssi = client->getRssi();
    if (rssi < -100 || rssi >= 0) { LOCK(); rssi = gState.rssi; UNLOCK(); }
    LOCK(); gState.rssi = rssi; UNLOCK();
    static uint32_t lastRssiLog = 0;
    if (millis() - lastRssiLog > 15000) { lastRssiLog = millis(); logf("BLE-RSSI %d dBm", rssi); }
    drainQueue();
    cycle++;
    uint32_t took = millis() - cycleStart;   // mindestens 1 s pro Durchlauf
    if (took < 1000) vTaskDelay(pdMS_TO_TICKS(1000 - took));
  }

  if (client->isConnected()) client->disconnect();
}

static void bleTask(void*) {
  NimBLEDevice::init("ISDT-Monitor");
  NimBLEDevice::setPower(BLE_TX_POWER, ESP_BLE_PWR_TYPE_DEFAULT);
  NimBLEDevice::setPower(BLE_TX_POWER, ESP_BLE_PWR_TYPE_SCAN);
  NimBLEDevice::setPower(BLE_TX_POWER, ESP_BLE_PWR_TYPE_CONN_HDL0);
  NimBLEDevice::setMTU(247);
  ble_gap_event_listener_register(&gGapListener, gapListenerCb, nullptr);

  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(new ScanCallbacks(), true);
  scan->setActiveScan(true);
  // WLAN und BLE teilen sich beim C3 ein Funkteil: nur ~30 % der Zeit scannen,
  // sonst bekommt der Access Point keine Sendezeit.
  scan->setInterval(160);
  scan->setWindow(48);

  NimBLEClient* client = NimBLEDevice::createClient();
  client->setClientCallbacks(new ClientCallbacks(), true);
  // Supervision-Timeout 4 s (Einheit 10 ms). Achtung: mit 10 s trennte der P30
  // die Verbindung alle ~10 s - nicht erhoehen.
  client->setConnectionParams(12, 24, 0, 400);
  client->setConnectTimeout(10);

  for (;;) {
    if (gReqRebind) { loadBindUuid(true); gReqRebind = false; }
    gReqReconnect = false;

    setState("scanning");
    gFound = false;
    scan->start(ISDT_SCAN_SECONDS, false);   // blockierend
    scan->clearResults();
    if (!gFound) { vTaskDelay(pdMS_TO_TICKS(2000)); continue; }   // Funkpause fuer WLAN

    runSession(client);
    LOCK(); gState.protocolOk = false; UNLOCK();
    setState("disconnected");
    vTaskDelay(pdMS_TO_TICKS(2000));
  }
}

// ---------------------------------------------------------------------------
// Oeffentliche API
// ---------------------------------------------------------------------------
void isdtBegin() {
  gMutex = xSemaphoreCreateMutex();
  gRxQueue = xQueueCreate(12, sizeof(RxFrame));
  loadBindUuid(false);
  xTaskCreate(bleTask, "isdt_ble", 8192, nullptr, 5, nullptr);
}

void isdtRequestReconnect() { gReqReconnect = true; }
void isdtRequestRebind()    { gReqRebind = true; }

String isdtDataJson() {
  // Snapshot unter Mutex, JSON ausserhalb bauen
  IsdtState* s = new IsdtState;
  LOCK(); *s = gState; UNLOCK();
  uint32_t now = millis();

  String j;
  j.reserve(4096);
  j += "{\"state\":\"" + jsonEsc(s->state) + "\"";
  j += ",\"enumSet\":\"" ISDT_ENUM_SET "\"";
  j += ",\"name\":\"" + jsonEsc(s->name) + "\"";
  j += ",\"addr\":\"" + jsonEsc(s->addr) + "\"";
  j += ",\"model\":\"" + jsonEsc(s->modelId) + "\"";
  j += ",\"serial\":\"" + jsonEsc(s->serial) + "\"";
  j += ",\"hw\":\"" + jsonEsc(s->hw) + "\",\"fw\":\"" + jsonEsc(s->fw) + "\"";
  j += ",\"rssi\":" + String(s->rssi);
  j += ",\"mtu\":" + String(s->mtu);
  j += ",\"alarmTone\":" + String(s->alarmTone);
  j += ",\"protocolOk\":" + String(s->protocolOk ? "true" : "false");
  j += ",\"connectedS\":" + String(s->connectedSinceMs ? (now - s->connectedSinceMs) / 1000 : 0);
  j += ",\"lastRxAgoMs\":" + String(s->lastRxMs ? now - s->lastRxMs : -1);
  j += ",\"frames\":" + String(s->frames) + ",\"timeouts\":" + String(s->timeouts);
  j += ",\"uptimeS\":" + String(now / 1000);
  j += ",\"channels\":[";
  bool first = true;
  for (int i = 0; i < ISDT_MAX_CHANNELS; i++) {
    const IsdtChannel& c = s->ch[i];
    if (!c.seen) continue;
    if (!first) j += ",";
    first = false;
    j += "{\"ch\":" + String(i);
    j += ",\"ageMs\":" + String(now - c.lastUpdateMs);
    if (c.hasState) {
      j += ",\"workState\":" + String(c.workState);
      j += ",\"capacityPct\":" + String(c.capacityPct);
      j += ",\"capacityMah\":" + String(c.capacityMah);
      j += ",\"energyMwh\":" + String(c.energyMwh);
      j += ",\"periodS\":" + String(c.periodMs / 1000);
      j += ",\"batteryType\":" + String(c.batteryType);
      j += ",\"cellCount\":" + String(c.cellCount);
      j += ",\"fullVoltageMv\":" + String(c.fullVoltageMv);
      j += ",\"workCurrentMa\":" + String(c.workCurrentMa);
      j += ",\"minInputMv\":" + String(c.minInputMv);
      j += ",\"maxOutPowerMw\":" + String(c.maxOutPowerMw);
      j += ",\"errorCode\":" + String(c.errorCode);
    }
    if (c.hasElectric) {
      j += ",\"inputMv\":" + String(c.inputMv);
      j += ",\"inputMa\":" + String(c.inputMa);
      j += ",\"outputMv\":" + String(c.outputMv);
      j += ",\"chargeMa\":" + String(c.chargeMa);
      j += ",\"cells\":[";
      for (int k = 0; k < c.numCells; k++) { if (k) j += ","; j += String(c.cellMv[k]); }
      j += "]";
    }
    if (c.hasTemp) {
      j += ",\"tempC\":" + String(c.tempC);
      if (c.temp2C != INT16_MIN) j += ",\"temp2C\":" + String(c.temp2C);
      if (c.e9Byte3 != INT16_MIN) j += ",\"e9Byte3\":" + String(c.e9Byte3);
    }
    if (c.hasIr) {
      j += ",\"ir\":[";
      for (int k = 0; k < c.numIr; k++) { if (k) j += ","; j += String(c.ir[k]); }
      j += "]";
    }
    j += "}";
  }
  j += "]}";
  delete s;
  return j;
}

String isdtDebugJson() {
  String j;
  j.reserve(8192);
  LOCK();
  j += "{\"log\":[";
  for (int i = 0; i < gLogCount; i++) {
    int idx = (gLogHead - gLogCount + i + LOG_LINES) % LOG_LINES;
    if (i) j += ",";
    j += "\"" + jsonEsc(gLog[idx]) + "\"";
  }
  j += "],\"raw\":[";
  for (int i = 0; i < gRawCount; i++) {
    int idx = (gRawHead - gRawCount + i + RAW_LINES) % RAW_LINES;
    if (i) j += ",";
    j += "\"" + jsonEsc(gRaw[idx]) + "\"";
  }
  j += "],\"scan\":[";
  uint32_t now = millis();
  for (int i = 0; i < gScanCount; i++) {
    const ScanEntry& e = gScan[i];
    if (i) j += ",";
    j += "{\"addr\":\"" + jsonEsc(e.addr) + "\",\"name\":\"" + jsonEsc(e.name) +
         "\",\"mfg\":\"" + jsonEsc(e.mfg) + "\",\"rssi\":" + String(e.rssi) +
         ",\"isdt\":" + (e.isdt ? "true" : "false") +
         ",\"agoS\":" + String((now - e.lastSeenMs) / 1000) + "}";
  }
  j += "],\"services\":\"" + jsonEsc(gServices.c_str()) + "\"}";
  UNLOCK();
  return j;
}
