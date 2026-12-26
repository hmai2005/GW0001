#pragma once
#include <Arduino.h>

#include "GW_Config.h"

#define LED_WIFI_PIN 5  // Active LOW, D7 tren PCB

bool initWiFi();
void stopWiFi();
void printWiFiStatus();

// network_manager
void initNetwork();
void serviceNetwork();
void sendPendingDataSelected();
bool wifiInUse();

void handleConsole();
bool stationConnected();
void prepareForOTA();
void serviceFileTransfer();
