#pragma once
#include <stdint.h>
#include <stdbool.h>

// PCB Gateway ESP32-S3
#define ADC_POWER_PIN 7
#define LED_DEBUG_PIN 4       // LOW = ON
#define BUZZER_PIN 14         // HIGH = ON, transistor NPN

// R33 = 10k, R45 = 10k: ADC_PWR = +5VD / 2
// All thresholds are voltages AT THE ADC PIN, in mV.
#define ADC_NOMINAL_MV 2500u
#define ADC_LOW_MV     2350u
#define ADC_OK_MV      2350u
#define ADC_MAX_MV     2650u
#define POWER_DROP_MV    50u
#define POWER_RECOVER_MV 25u

#ifdef __cplusplus
extern "C" {
#endif
void initPower(void);
void printPower(void);
bool powerReady(void);
#ifdef __cplusplus
}
#include <Arduino.h>
bool currentPowerFields(String &text);
String powerStatusFields(); // mv,state; compatible with v1.2.0 STATUS
#endif
bool readPowerRegisters(uint16_t &mv,uint16_t &level);
