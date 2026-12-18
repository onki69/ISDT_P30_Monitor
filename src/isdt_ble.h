#pragma once
#include <Arduino.h>
#include "config.h"

// Startet den BLE-Task (Scan, Verbinden, Koppeln, Polling)
void isdtBegin();

// JSON fuer das Web-UI
String isdtDataJson();    // Messwerte + Verbindungsstatus
String isdtDebugJson();   // Log, Rohframes, Scan-Liste, GATT-Services

// Aktionen aus dem Web-UI
void isdtRequestReconnect();
void isdtRequestRebind();   // neue Bind-UUID erzeugen (erneuter Tastendruck noetig)
