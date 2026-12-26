#include "nodes.h"
// GW001 / ESP32-S3. Open this sketch and edit GW_Config.h before building.
#include "GW_Config.h"
#include <SPI.h>
#include <SD.h>
#include <Wire.h>
#include <Ethernet.h>
#include <WiFi.h>
#include <Update.h>
#include "main.h"
#include "rs485.h"
#include "storage.h"
#include "ethernet_gateway.h"
#include "network.h"
#include "ota.h"
#include "power.h"
#include "adc.h"
#include "rtc.h"
#include "pipeline.h"

static_assert(ETH_CS != SD_CS, "Ethernet va SD trung CS");

static unsigned long lastSendTime = 0;


void gatewayLog(const char *text) {
    Serial.println(text);
}

// =====================================
// KHOI TAO HE THONG
// =====================================
void setup() {

    Serial.begin(115200);
    // Gateway khoi dong ngay, khong cho Serial Monitor.

    Serial.println("[BOOT] " GW_BUILD_ID);

    Serial.println();
    Serial.println("============================");
    Serial.println(" GATEWAY RS485 + SD + ETH + WIFI");
    Serial.println("============================");

    // LED WiFi tat ngay khi khoi dong (Ethernet mac dinh).
    pinMode(LED_WIFI_PIN, OUTPUT);
    digitalWrite(LED_WIFI_PIN, HIGH);

    // Giu MAX3485 o che do nhan trong khi khoi tao cac khoi.
    pinMode(RS485_DIR, OUTPUT);
    digitalWrite(RS485_DIR, LOW);

    if(!initEventQueue())Serial.println("[POWER] EVENT QUEUE FAILED");
    initPower();
    initOTA();
    initRTC();

    // Dat hai CS ve trang thai khong chon
    pinMode(ETH_CS, OUTPUT);
    digitalWrite(ETH_CS, HIGH);

    pinMode(SD_CS, OUTPUT);
    digitalWrite(SD_CS, HIGH);

    bool ethernetReady = initEthernet();
    bool sdReady = initSD();
    initNetwork();

    // Khoi tao UART1 sau cac khoi SPI, I2C va network.
    loadPoll();
    initRS485();
    if(sdReady&&!startPipeline())Serial.println("[PIPE] START FAILED - DATA PAUSED");
    else if(sdReady)Serial.println("[PIPE] RS485 + SD TASKS READY");

    Serial.printf(
        "[SYSTEM] SD=%s | ETH=%s\n",
        sdReady ? "OK" : "ERROR",
        ethernetReady ? "OK" : "ERROR"
    );
}

// =====================================
// VONG LAP CHINH
// =====================================
void loop() {
    printPipelineStatus();
    handleOTAButton();
    handleConsole();
    serviceNetwork();
    printADC();
    serviceFileTransfer();
    if (millis()-lastSendTime>=SEND_PERIOD) {
        lastSendTime=millis();
        sendPendingDataSelected();
    }
    if (!storageReady()) {
        static uint32_t last=0;
        if(millis()-last>=2000) { last=millis(); Serial.println("[SD] NOT READY - data paused"); }
    }
    delay(1);
}
