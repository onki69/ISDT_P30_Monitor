// ISDT P30 Monitor
// ESP32-C3 liest per Bluetooth LE die Daten eines ISDT Ladegeraets
// und stellt sie auf einem Webserver dar.

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <esp_wifi.h>
#include "config.h"
#include "isdt_ble.h"
#include "web_ui.h"

static WebServer server(80);

// Heimnetz-Zugangsdaten: aus NVS (ueber die Weboberflaeche gesetzt),
// sonst Vorgabe aus config.h
static String gStaSsid, gStaPass;
static bool   gStaMode = false;          // true = mit Heimnetz verbunden
static uint32_t gApSinceMs = 0;          // AP-Fallback aktiv seit

static const uint32_t STA_RETRY_MS = 5UL * 60UL * 1000UL;   // Heimnetz erneut versuchen

static String jsonEsc(const String& s) {
  String o;
  for (char c : s) {
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}

static void loadWifiCreds() {
  Preferences p;
  p.begin("wifi", false);
  gStaSsid = p.isKey("ssid") ? p.getString("ssid") : String(WIFI_SSID);
  gStaPass = p.isKey("pass") ? p.getString("pass") : String(WIFI_PASS);
  p.end();
}

static void setupWifi() {
  loadWifiCreds();
  WiFi.setHostname(MDNS_HOST);
  if (gStaSsid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(gStaSsid.c_str(), gStaPass.c_str());
    WiFi.setTxPower(WIFI_STA_TX_POWER);
    Serial.printf("WLAN: verbinde mit %s", gStaSsid.c_str());
    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < WIFI_CONNECT_TIMEOUT_MS) {
      delay(300);
      Serial.print('.');
    }
    Serial.println();
    gStaMode = WiFi.status() == WL_CONNECTED;
  }
  if (gStaMode) {
    WiFi.setAutoReconnect(true);
    // Modem-Sleep: das Funkteil wacht nur zu den Router-Beacons auf, dazwischen hat
    // Bluetooth die Antenne. Ohne Sleep reisst die BLE-Verbindung zum P30 ab.
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    Serial.printf("WLAN verbunden, IP %s, RSSI %d dBm, Kanal %d\n",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI(), WiFi.channel());
  } else {
    // Reiner AP-Modus (AP+STA nur kurz waehrend einer Netzwerksuche, da es die
    // BLE-Verbindung zum Ladegeraet stoert)
    WiFi.disconnect(false, true);
    WiFi.setAutoReconnect(false);
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS, AP_CHANNEL);
    WiFi.setTxPower(WIFI_TX_POWER);
    gApSinceMs = millis();
    Serial.printf("Access Point '%s' gestartet, IP %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
  }
  if (MDNS.begin(MDNS_HOST)) {
    MDNS.addService("http", "tcp", 80);
    Serial.printf("mDNS: http://%s.local\n", MDNS_HOST);
  }
}

static void restartSoon() {
  delay(500);   // Antwort noch ausliefern
  ESP.restart();
}

static void setupWeb() {
  server.on("/", HTTP_GET, [] {
    server.send_P(200, "text/html; charset=utf-8", INDEX_HTML);
  });
  server.on("/api/data", HTTP_GET, [] {
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", isdtDataJson());
  });
  server.on("/api/debug", HTTP_GET, [] {
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", isdtDebugJson());
  });
  server.on("/api/reconnect", HTTP_POST, [] {
    isdtRequestReconnect();
    server.send(200, "application/json", "{\"ok\":true}");
  });
  server.on("/api/rebind", HTTP_POST, [] {
    isdtRequestRebind();
    server.send(200, "application/json", "{\"ok\":true}");
  });

  // --- WLAN-Einrichtung ---
  server.on("/api/wifi", HTTP_GET, [] {
    String j = "{\"mode\":\"";
    j += gStaMode ? "sta" : "ap";
    j += "\",\"savedSsid\":\"" + jsonEsc(gStaSsid) + "\"";
    j += ",\"connected\":" + String(WiFi.status() == WL_CONNECTED ? "true" : "false");
    j += ",\"ip\":\"" + (gStaMode ? WiFi.localIP().toString() : WiFi.softAPIP().toString()) + "\"";
    j += ",\"rssi\":" + String(gStaMode ? WiFi.RSSI() : 0);
    j += ",\"apSsid\":\"" AP_SSID "\",\"host\":\"" MDNS_HOST "\"}";
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", j);
  });
  server.on("/api/wifi/scan", HTTP_GET, [] {
    bool apOnly = WiFi.getMode() == WIFI_AP;
    if (apOnly) WiFi.mode(WIFI_AP_STA);      // Suche braucht die STA-Schnittstelle
    int n = WiFi.scanNetworks(false, false);
    String j = "[";
    int count = 0;
    for (int i = 0; i < n && count < 25; i++) {
      String s = WiFi.SSID(i);
      if (!s.length()) continue;
      bool dup = false;   // gleiche SSID (mehrere Access Points) nur einmal
      for (int k = 0; k < i; k++) if (WiFi.SSID(k) == s) { dup = true; break; }
      if (dup) continue;
      if (count++) j += ",";
      j += "{\"ssid\":\"" + jsonEsc(s) + "\",\"rssi\":" + String(WiFi.RSSI(i)) +
           ",\"open\":" + (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "true" : "false") + "}";
    }
    j += "]";
    WiFi.scanDelete();
    if (apOnly) WiFi.mode(WIFI_AP);
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", j);
  });
  server.on("/api/wifi", HTTP_POST, [] {
    String ssid = server.arg("ssid");
    String pass = server.arg("pass");
    ssid.trim();
    if (!ssid.length() || ssid.length() > 32 || pass.length() > 64) {
      server.send(400, "application/json", "{\"ok\":false,\"err\":\"Ungueltige SSID oder Passwort\"}");
      return;
    }
    Preferences p;
    p.begin("wifi", false);
    p.putString("ssid", ssid);
    p.putString("pass", pass);
    p.end();
    Serial.printf("Heimnetz gespeichert: %s - Neustart\n", ssid.c_str());
    server.send(200, "application/json", "{\"ok\":true}");
    restartSoon();
  });
  server.on("/api/wifi/reset", HTTP_POST, [] {
    Preferences p;
    p.begin("wifi", false);
    p.putString("ssid", "");   // leer = Access-Point-Modus (ueberschreibt auch config.h)
    p.putString("pass", "");
    p.end();
    Serial.println("Heimnetz geloescht - Neustart im AP-Modus");
    server.send(200, "application/json", "{\"ok\":true}");
    restartSoon();
  });

  server.onNotFound([] { server.send(404, "text/plain", "Not found"); });
  server.begin();
}

void setup() {
  Serial.begin(115200);
  delay(1500);   // USB-CDC Zeit geben
  Serial.println("\n=== ISDT P30 Monitor ===");
  setupWifi();
  setupWeb();
  isdtBegin();
}

void loop() {
  server.handleClient();

  // Diagnose: WLAN-Signal im Heimnetz-Betrieb alle 30 s melden
  static uint32_t lastRssiLog = 0;
  if (gStaMode && millis() - lastRssiLog > 30000) {
    lastRssiLog = millis();
    Serial.printf("WLAN: %s, RSSI %d dBm\n", WiFi.status() == WL_CONNECTED ? "verbunden" : "GETRENNT", WiFi.RSSI());
  }

  if (WiFi.getMode() & WIFI_AP) {
    // Diagnose: Anzahl verbundener WLAN-Clients im AP-Modus melden
    static uint8_t lastStations = 0;
    uint8_t n = WiFi.softAPgetStationNum();
    if (n != lastStations) {
      Serial.printf("AP: %u Client(s) verbunden\n", n);
      lastStations = n;
    }
    // Heimnetz konfiguriert, aber beim Start nicht erreichbar (z.B. Router aus):
    // alle 5 min neu starten und erneut versuchen - aber nur, wenn niemand am AP haengt
    if (!gStaMode && gStaSsid.length() && n == 0 && millis() - gApSinceMs > STA_RETRY_MS) {
      Serial.println("Heimnetz erneut versuchen - Neustart");
      ESP.restart();
    }
  }
  delay(2);
}
