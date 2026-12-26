#include "adc.h"
#include "main.h"
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <stdio.h>

// Moi 40 ms doc mot kenh, luan phien AIN0 / AIN1.
// Trung binh 8 mau/kenh, khong delay trong powerTask.
static constexpr uint32_t SAMPLE_MS = 40;
static constexpr uint32_t LOG_MS = 1000;
static constexpr uint32_t STALE_MS = 2000;
static constexpr uint8_t ADC_AVERAGE = 8;

static const uint8_t pins[2] = {AIN0_PIN, AIN1_PIN};
static uint32_t sums[2] = {};
static uint8_t counts[2] = {};
static uint8_t channel = 0;
static uint32_t lastSample = 0;

static portMUX_TYPE adcMux = portMUX_INITIALIZER_UNLOCKED;
static ADCReading latest = {};
static uint8_t validMask = 0;

void initADC() {
    pinMode(AIN0_PIN, INPUT);
    pinMode(AIN1_PIN, INPUT);

    analogReadResolution(12);
    analogSetPinAttenuation(AIN0_PIN, ADC_11db);
    analogSetPinAttenuation(AIN1_PIN, ADC_11db);

    gatewayLog("[ADC] AIN0=GPIO2 | AIN1=GPIO1 | READY");
}

static uint32_t toInputMv(uint32_t adcMv) {
    // Vin = Vadc * (Rtop + Rbottom) / Rbottom.
    // Lam tron ve mV.
    return (adcMv * (ADC_R_TOP_OHM + ADC_R_BOTTOM_OHM)
            + ADC_R_BOTTOM_OHM / 2) / ADC_R_BOTTOM_OHM;
}

void serviceADC(bool enabled) {
    // Uu tien giam sat nguon, khong doc AIN khi nguon bat thuong.
    if (!enabled) {
        sums[0] = sums[1] = 0;
        counts[0] = counts[1] = 0;
        channel = 0;

        portENTER_CRITICAL(&adcMux);
        validMask = 0;
        portEXIT_CRITICAL(&adcMux);
        return;
    }

    uint32_t now = millis();
    if ((uint32_t)(now - lastSample) < SAMPLE_MS) return;
    lastSample = now;

    uint8_t i = channel;
    channel ^= 1u;

    sums[i] += analogReadMilliVolts(pins[i]);
    if (++counts[i] < ADC_AVERAGE) return;

    uint32_t mv = (sums[i] + ADC_AVERAGE / 2) / ADC_AVERAGE;
    sums[i] = 0;
    counts[i] = 0;

    portENTER_CRITICAL(&adcMux);
    latest.adcMv[i] = mv;
    latest.inputMv[i] = toInputMv(mv);
    latest.sampledAt = millis();
    validMask |= (1u << i);
    portEXIT_CRITICAL(&adcMux);
}

bool getADCReading(ADCReading &reading) {
    portENTER_CRITICAL(&adcMux);
    reading = latest;
    bool valid = (validMask == 0x03);
    portEXIT_CRITICAL(&adcMux);

    return valid &&
           (uint32_t)(millis() - reading.sampledAt) <= STALE_MS;
}

void printADC() {
    static uint32_t lastPrint = 0;
    uint32_t now = millis();
    if ((uint32_t)(now - lastPrint) < LOG_MS) return;
    lastPrint = now;

    ADCReading a;
    if (!getADCReading(a)) return;

    char line[152];
    snprintf(line, sizeof(line),
             "[ADC] AIN0=%lu mV (GPIO2=%lu mV) | AIN1=%lu mV (GPIO1=%lu mV)",
             (unsigned long)a.inputMv[0],
             (unsigned long)a.adcMv[0],
             (unsigned long)a.inputMv[1],
             (unsigned long)a.adcMv[1]);

    gatewayLog(line);
}
