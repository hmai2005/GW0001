#pragma once

#include <Arduino.h>

#define RTC_SDA 47
#define RTC_SCL 48

void initRTC();

String rtcTimestamp();

// UTC Unix seconds from a validated NTP response.
// Returns true when RTC is within tolerance or a write is verified.
// adjusted is true only when the DS1307 was successfully written.
bool syncRTCFromNtp(uint64_t utcSeconds, bool &adjusted);
