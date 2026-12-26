#pragma once
#include <Arduino.h>
struct Sample {
    uint8_t node;
    uint32_t uptime;
    int16_t temperature;
    uint16_t humidity;
    char stamp[26];
};
struct PowerEvent {
    uint32_t uptime, mv;
    bool warning;
};
bool startPipeline();
bool pausePipeline();
void resumePipeline();
void printPipelineStatus();
void pipelinePowerEvent(bool warning, uint32_t mv, uint32_t uptime);
bool takePowerEvent(PowerEvent &event);
bool initEventQueue();
