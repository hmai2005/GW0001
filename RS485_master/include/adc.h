#pragma once
#include <stdint.h>

#define AIN0_PIN 2
#define AIN1_PIN 1

#define ADC_R_TOP_OHM    24000UL
#define ADC_R_BOTTOM_OHM 10000UL

struct ADCReading {
    uint32_t adcMv[2];      // Dien ap tai chan ESP32-S3
    uint32_t inputMv[2];    // Dien ap dau vao truoc phan ap
    uint32_t sampledAt;
};

// Goi mot lan truoc khi khoi tao powerTask.
void initADC();

// Chi goi tu powerTask, sau khi da xu ly ADC_PWR.
void serviceADC(bool enabled);

// Doc anh chup du lieu da loc, khong truy cap ADC.
bool getADCReading(ADCReading &reading);

// Goi tu loop(); gioi han in log moi 1000 ms.
void printADC();
