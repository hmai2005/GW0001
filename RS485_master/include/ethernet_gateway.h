
#pragma once

#include <Arduino.h>

// ===============================
// W5500 - ESP32-S3
// ===============================
#define ETH_CS      9
#define ETH_MOSI    17
#define ETH_MISO    18
#define ETH_SCK     8
#define ETH_RST     15
#define ETH_INT     16

// LED ETH tren PCB
// GPIO6 - Active LOW
#define LED_ETH_PIN 6

// Thoi gian duy tri trang thai TCP/ACK (khong dieu khien LED PHY)
#define ETH_ACK_VALID_MS 8000UL

// Khoi tao W5500
bool initEthernet();

// Gui ban ghi ton dong tren SD va cho ACK
bool ethernetExchange(const String &request,String &reply);
bool ethernetProbe();
bool ethernetLinkReady();
void closeEthernetSession();

// Cap nhat LED lien tuc trong loop()
void serviceEthernetLed();

// Ham tuong thich neu code cu dang goi
void updateEthernetLED();

// Bao nhan ACK hop le
void ethernetAckSuccess();

// Bao mat ket noi hoac chuyen che do
void ethernetDisconnected();

// Kiem tra trang thai giao tiep voi Server
bool ethernetServerConnected();
bool sendBlock(const uint8_t *data,size_t size,String &reply,uint32_t &txUs,uint32_t &waitUs,bool more);
