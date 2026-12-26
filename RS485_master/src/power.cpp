#include "power.h"
#include "adc.h"
#include "main.h"
#include "pipeline.h"
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdio.h>

enum PowerStatus { PWR_LEARNING, PWR_NORMAL, PWR_WARNING };

struct PowerSample {
    PowerStatus state;
    uint32_t mv;
    uint32_t raw;
    uint32_t referenceMv;
    uint32_t sampledAt;
    bool clipped;
    bool healthy;
};

static constexpr uint32_t SAMPLE_MS = 20;
static constexpr uint32_t LEARN_MS = 500;
static constexpr uint32_t RECOVER_MS = 2000;
static constexpr uint32_t STALE_MS = 100;
static constexpr uint32_t LOG_MS = 1000;
static constexpr uint8_t CONFIRM_SAMPLES = 2;
static constexpr uint8_t ADC_SAMPLES = 4;

static portMUX_TYPE powerMux = portMUX_INITIALIZER_UNLOCKED;
static PowerSample latest = {PWR_LEARNING, 0, 0, 0, 0, false, false};
static bool taskCreated = false;

static PowerSample getPowerSample() {
    portENTER_CRITICAL(&powerMux);
    PowerSample s = latest;
    portEXIT_CRITICAL(&powerMux);
    return s;
}

static const char *stateName(PowerStatus state) {
    return state == PWR_NORMAL ? "NORMAL" :
           state == PWR_WARNING ? "WARNING" : "LEARNING";
}

static void publishSample(const PowerSample &s) {
    portENTER_CRITICAL(&powerMux);
    latest = s;
    portEXIT_CRITICAL(&powerMux);
}

static bool inRange(const PowerSample &s) {
    return !s.clipped && s.mv >= ADC_LOW_MV && s.mv <= ADC_MAX_MV;
}

static uint32_t dropFromReference(const PowerSample &s) {
    return s.referenceMv > s.mv ? s.referenceMv - s.mv : 0;
}

// OTA uses this gate. Reject the FIRST bad sample, stale ADC and learning.
bool powerReady(void) {
    PowerSample s = getPowerSample();
    return s.state == PWR_NORMAL && s.healthy &&
           inRange(s) &&
           (uint32_t)(millis() - s.sampledAt) <= STALE_MS;
}

void printPower(void) {
    PowerSample s = getPowerSample();
    char line[192];
    snprintf(line, sizeof(line),
             "[PWR] GPIO7=%lu mV | 5VD_EST=%lu mV | REF=%lu mV | DROP=%lu mV | RAW=%lu%s | %s",
             (unsigned long)s.mv,
             (unsigned long)(2u * s.mv),
             (unsigned long)s.referenceMv,
             (unsigned long)dropFromReference(s),
             (unsigned long)s.raw,
             s.clipped ? " CLIPPED" : "",
             stateName(s.state));
    gatewayLog(line);
}

static void readADC(PowerSample &s) {
    uint32_t rawSum = 0, mvSum = 0;
    s.clipped = false;
    for (uint8_t i = 0; i < ADC_SAMPLES; ++i) {
        uint16_t raw = analogRead(ADC_POWER_PIN);
        uint32_t mv = analogReadMilliVolts(ADC_POWER_PIN);
        rawSum += raw;
        mvSum += mv;
        if (raw >= 4095) s.clipped = true;
    }
    s.raw = rawSum / ADC_SAMPLES;
    s.mv = mvSum / ADC_SAMPLES;
    s.sampledAt = millis();
}

static void updateAlarm(PowerStatus state, uint32_t elapsed) {
    bool warning = state == PWR_WARNING;
    // LED: 250ms ON / 250ms OFF.
    digitalWrite(LED_DEBUG_PIN, warning && elapsed % 500u < 250u ? LOW : HIGH);
    // Active buzzer via NPN: short beeps to reduce load on the supercapacitor.
    digitalWrite(BUZZER_PIN, warning && elapsed % 500u < 150u ? HIGH : LOW);
}

static void powerTask(void *) {
    PowerSample s = {PWR_LEARNING, 0, 0, 0, 0, false, false};
    uint32_t learnStart = 0, learnSum = 0, learnCount = 0;
    uint32_t recoverStart = 0, warningStart = 0, lastPrint = 0;
    bool recovering = false;
    uint8_t badCount = 0;
    TickType_t period = pdMS_TO_TICKS(SAMPLE_MS);
    if (!period) period = 1;
    TickType_t wake = xTaskGetTickCount();

    for (;;) {
        readADC(s);
        uint32_t now = s.sampledAt;
        PowerStatus previous = s.state;
        bool valid = inRange(s);

        if (s.state == PWR_LEARNING) {
            s.healthy = false;
            // Never accept a low / clipped input as the normal reference.
            if (!valid) {
                s.state = PWR_WARNING;
                learnCount = learnSum = 0;
                recovering = false;
            } else {
                if (!learnCount) learnStart = now;
                // Reject an early fall while learning a reference.
                uint32_t runningRef = learnCount ? learnSum / learnCount : s.mv;
                if (runningRef > s.mv && runningRef - s.mv >= POWER_DROP_MV) {
                    s.referenceMv = runningRef;
                    s.state = PWR_WARNING;
                    learnCount = learnSum = 0;
                    recovering = false;
                } else {
                    learnSum += s.mv;
                    ++learnCount;
                    if ((uint32_t)(now - learnStart) >= LEARN_MS) {
                        s.referenceMv = learnSum / learnCount;
                        s.state = PWR_NORMAL;
                        s.healthy = dropFromReference(s) < POWER_DROP_MV;
                        badCount = 0;
                    }
                }
            }
        } else if (s.state == PWR_NORMAL) {
            // Fixed reference: never chase a falling voltage or a noisy peak.
            bool dropped = dropFromReference(s) >= POWER_DROP_MV;
            s.healthy = valid && !dropped;
            // Hard low/high/clipping: alarm on first sample.
            if (!valid) {
                s.state = PWR_WARNING;
                recovering = false;
            } else if (dropped) {
                if (++badCount >= CONFIRM_SAMPLES) {
                    s.state = PWR_WARNING;
                    recovering = false;
                }
            } else {
                badCount = 0;
            }
        } else {
            s.healthy = false;
            // Hysteresis: recover to within 25mV of the healthy reference.
            bool good = valid && (!s.referenceMv ||
                                  dropFromReference(s) <= POWER_RECOVER_MV);
            if (!good) {
                recovering = false;
            } else {
                if (!recovering) {
                    recovering = true;
                    recoverStart = now;
                }
                if ((uint32_t)(now - recoverStart) >= RECOVER_MS) {
                    recovering = false;
                    badCount = 0;
                    if (!s.referenceMv) {
                        learnCount = learnSum = 0;
                        s.state = PWR_LEARNING;
                    } else {
                        s.state = PWR_NORMAL;
                        s.healthy = true;
                    }
                }
            }
        }

        if (s.state == PWR_WARNING && previous != PWR_WARNING) {
            warningStart = now;
            s.healthy = false;
        }

        // Drive alarms before Serial logging: no network dependency.
        publishSample(s);
        updateAlarm(s.state, now - warningStart);
        if (previous != s.state) {
            if(s.state==PWR_WARNING || (s.state==PWR_NORMAL && previous==PWR_WARNING))
                pipelinePowerEvent(s.state==PWR_WARNING,s.mv,now);
            if (s.state == PWR_WARNING)
                gatewayLog("[PWR] WARNING - SOURCE VOLTAGE DROPPING");
            else if (s.state == PWR_NORMAL)
                gatewayLog("[PWR] POWER STABLE - ALARM OFF");
            else
                gatewayLog("[PWR] LEARNING REFERENCE");
            printPower();
            lastPrint = now;
        } else if ((uint32_t)(now - lastPrint) >= LOG_MS) {
            lastPrint = now;
            printPower();
        }
        serviceADC(powerReady());
        vTaskDelayUntil(&wake, period);
    }
}

void initPower(void) {
    if (taskCreated) return;

    initADC();

    pinMode(LED_DEBUG_PIN, OUTPUT);
    pinMode(BUZZER_PIN, OUTPUT);
    digitalWrite(LED_DEBUG_PIN, HIGH);
    digitalWrite(BUZZER_PIN, LOW);

    pinMode(ADC_POWER_PIN, INPUT);
    analogReadResolution(12);
    analogSetPinAttenuation(ADC_POWER_PIN, ADC_11db);

    if (xTaskCreate(powerTask, "power", 4096, nullptr, 2, nullptr) == pdPASS) {
        taskCreated = true;
        gatewayLog("[PWR] MONITOR READY - R33=10k R45=10k");
    } else {
        PowerSample failed = getPowerSample();
        failed.state = PWR_WARNING;
        failed.healthy = false;
        publishSample(failed);
        digitalWrite(LED_DEBUG_PIN, LOW);
        gatewayLog("[PWR] TASK FAILED - OTA BLOCKED");
    }
}

// Retain the two-field format used by network_manager.cpp v1.2.0.
String powerStatusFields() {
    PowerSample s = getPowerSample();
    return String(s.mv) + "," + stateName(s.state);
}

bool currentPowerFields(String &text) {
    PowerSample s = getPowerSample();
    if (s.sampledAt == 0 || (uint32_t)(millis() - s.sampledAt) > STALE_MS) return false;
    text = String(s.mv) + "," + stateName(s.state);
    return true;
}

// One coherent power snapshot. Zero volts is a valid measured value.
bool readPowerRegisters(uint16_t &mv,uint16_t &level) {
    PowerSample s=getPowerSample();
    if (!s.sampledAt || (uint32_t)(millis()-s.sampledAt)>STALE_MS) return false;
    mv=uint16_t(s.mv);
    level=s.state==PWR_WARNING ? 2 : s.state==PWR_NORMAL ? 1 : 0;
    return true;
}
