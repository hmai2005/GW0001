#pragma once
#include <Arduino.h>

#define OTA_BUTTON_PIN 21
#define OTA_HOLD_TIME 4000UL
#define OTA_DEBOUNCE 50UL

void initOTA();
void handleOTAButton();
void requestOTA();
bool otaCanStart();

const String &otaIdentity();
void requestStationWiFiOTA();
