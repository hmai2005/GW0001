#pragma once
#include <Arduino.h>

#define RS485_TX 40
#define RS485_RX 42
#define RS485_DIR 41
#define RS485_TIMEOUT 300UL

void initRS485();
#include "pipeline.h"
bool pollNode(int nodeID, Sample &sample);

// Doc dong UART hoac TCP
bool readLine(Stream &port, String &line, unsigned long timeout);
