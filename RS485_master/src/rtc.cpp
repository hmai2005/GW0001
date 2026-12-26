#include "rtc.h"
#include "power.h"
#include <Wire.h>
#include <freertos/semphr.h>
static SemaphoreHandle_t rtcLock=nullptr;
static bool rtcBusReady=false;
#include <stdio.h>
#include <string.h>

#define RTC_ADDRESS 0x68

// true : Cai dat thoi gian khi khoi dong
// false: Giu nguyen thoi gian trong RTC
#include "GW_Config.h"

// =====================================
// CHUYEN DOI BCD
// =====================================

static uint8_t decToBCD(int value) {
    return ((value / 10) << 4) | (value % 10);
}

static int bcdToDec(uint8_t value) {
    return (value >> 4) * 10 + (value & 0x0F);
}

static bool validBCD(uint8_t value) {
    return (value & 0x0F) <= 9 &&
           (value >> 4) <= 9;
}

// =====================================
// TINH THU TRONG TUAN
// Chu nhat = 1, Thu hai = 2
// =====================================

static int dayOfWeek(int year, int month, int day) {

    static const int table[] = {
        0, 3, 2, 5, 0, 3,
        5, 1, 4, 6, 2, 4
    };

    if (month < 3) {
        year--;
    }

    return (year + year / 4
            - year / 100
            + year / 400
            + table[month - 1]
            + day) % 7 + 1;
}

// =====================================
// CAI DAT THOI GIAN RTC
// =====================================

// Validate the exact wire format, including dates and leap years.
static bool parseStamp(const String &stamp, int &y, int &m, int &d,
                       int &h, int &mi, int &sec) {
    if (stamp.length() != 25 || stamp.substring(19) != "+07:00") return false;
    const char *p = stamp.c_str();
    for (int i=0; i<19; ++i) {
        char expected = i==4 || i==7 ? '-' : i==10 ? 'T' : i==13 || i==16 ? ':' : 0;
        if (expected ? p[i]!=expected : (p[i]<'0'||p[i]>'9')) return false;
    }
    if (sscanf(p,"%4d-%2d-%2dT%2d:%2d:%2d",&y,&m,&d,&h,&mi,&sec)!=6) return false;
    static const int days[]={31,28,31,30,31,30,31,31,30,31,30,31};
    return y>=2000 && y<=2099 && m>=1 && m<=12 && d>=1 &&
           d<=days[m-1]+(m==2 && y%4==0) &&
           h>=0 && h<24 && mi>=0 && mi<60 && sec>=0 && sec<60;
}

static uint64_t seconds2000(int y, int m, int d, int h, int mi, int sec) {
    static const int days[]={31,28,31,30,31,30,31,31,30,31,30,31};
    uint32_t total=0;
    for (int i=2000;i<y;++i) total+=365+(i%4==0);
    for (int i=1;i<m;++i) total+=days[i-1]+(i==2 && y%4==0);
    total+=d-1;
    return uint64_t(total)*86400+3600*h+60*mi+sec;
}

// Caller owns RTC mutex (or setup is running before the tasks start).
static bool writeRTC(int year,int month,int day,int hour,int minute,int second) {
    Wire.beginTransmission(RTC_ADDRESS);

    Wire.write((uint8_t)0x00);

    // Bit CH = 0: khoi dong dao dong
    Wire.write(decToBCD(second) & 0x7F);

    Wire.write(decToBCD(minute));

    // Che do 24 gio
    Wire.write(decToBCD(hour));

    Wire.write(decToBCD(
        dayOfWeek(year, month, day)
    ));

    Wire.write(decToBCD(day));
    Wire.write(decToBCD(month));
    Wire.write(decToBCD(year % 100));

    return Wire.endTransmission() == 0;
}

static bool setRTCFromCompileTime() {

    char monthName[4] = {};

    int day, year;
    int hour, minute, second;

    if (sscanf(__DATE__, "%3s %d %d",
               monthName, &day, &year) != 3 ||
        sscanf(__TIME__, "%d:%d:%d",
               &hour, &minute, &second) != 3) {
        return false;
    }

    const char *months[] = {
        "Jan", "Feb", "Mar", "Apr",
        "May", "Jun", "Jul", "Aug",
        "Sep", "Oct", "Nov", "Dec"
    };

    int month = 0;

    for (int i = 0; i < 12; i++) {

        if (strcmp(monthName, months[i]) == 0) {
            month = i + 1;
            break;
        }
    }

    if (month == 0 || year < 2000 || year > 2099) {
        return false;
    }

    return writeRTC(year, month, day, hour, minute, second);
}

// =====================================
// DOC THOI GIAN THUC
// =====================================

static String readRTC() {

    Wire.beginTransmission(RTC_ADDRESS);
    Wire.write((uint8_t)0x00);

    if (Wire.endTransmission(false) != 0) {
        return "NA";
    }

    if (Wire.requestFrom(
            (uint8_t)RTC_ADDRESS,
            (uint8_t)7) != 7) {
        return "NA";
    }

    uint8_t data[7];

    for (int i = 0; i < 7; i++) {
        data[i] = Wire.read();
    }

    // Kiem tra bo dao dong RTC
    if (data[0] & 0x80) {
        return "NA";
    }

    // Kiem tra che do 24 gio
    if (data[2] & 0x40) {
        return "NA";
    }

    uint8_t sec = data[0] & 0x7F;
    uint8_t min = data[1] & 0x7F;
    uint8_t hour = data[2] & 0x3F;
    uint8_t day = data[4] & 0x3F;
    uint8_t month = data[5] & 0x1F;
    uint8_t year = data[6];

    if (!validBCD(sec) ||
        !validBCD(min) ||
        !validBCD(hour) ||
        !validBCD(day) ||
        !validBCD(month) ||
        !validBCD(year)) {

        return "NA";
    }

    int s = bcdToDec(sec);
    int mi = bcdToDec(min);
    int h = bcdToDec(hour);
    int d = bcdToDec(day);
    int m = bcdToDec(month);
    int y = 2000 + bcdToDec(year);

    const int days[] = {
        31, 28, 31, 30, 31, 30,
        31, 31, 30, 31, 30, 31
    };

    if (s > 59 || mi > 59 || h > 23 ||
        m < 1 || m > 12 || d < 1 ||
        d > days[m - 1] + (m == 2 && y % 4 == 0)) {

        return "NA";
    }

    // ISO 8601 - Mui gio Viet Nam UTC+7
    char timestamp[32];

    snprintf(
        timestamp,
        sizeof(timestamp),
        "%04d-%02d-%02dT%02d:%02d:%02d+07:00",
        y, m, d, h, mi, s
    );

    return String(timestamp);
}

// =====================================
// KHOI TAO RTC
// =====================================

String rtcTimestamp(){
    if(!rtcBusReady||!rtcLock||xSemaphoreTake(rtcLock,pdMS_TO_TICKS(100))!=pdTRUE)return "NA";
    String stamp=readRTC();
    xSemaphoreGive(rtcLock);
    return stamp;
}

// NTP provides UTC; the DS1307 stores Vietnam local time (UTC+7).
// Compare and, if necessary, write inside the same I2C mutex.
#ifndef RTC_NTP_MAX_DRIFT_SECONDS
#define RTC_NTP_MAX_DRIFT_SECONDS 2UL
#endif

bool syncRTCFromNtp(uint64_t utcSeconds, bool &adjusted) {
    adjusted = false;
    static constexpr uint64_t UNIX_2000 = 946684800ULL;
    static constexpr uint64_t UNIX_2020 = 1577836800ULL;
    static constexpr uint64_t UNIX_2100 = 4102444800ULL;
    static constexpr uint64_t VN_OFFSET = 7ULL * 3600;
    if (utcSeconds < UNIX_2020 || utcSeconds >= UNIX_2100 - VN_OFFSET ||
        !rtcBusReady || !rtcLock || !powerReady()) return false;

    const uint64_t target = utcSeconds + VN_OFFSET - UNIX_2000;
    uint32_t days = target / 86400ULL;
    uint32_t clock = target % 86400ULL;
    int y = 2000, m = 1;
    while (days >= uint32_t(365 + (y % 4 == 0))) {
        days -= 365 + (y % 4 == 0);
        ++y;
    }
    static const uint8_t daysInMonth[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    while (days >= uint32_t(daysInMonth[m-1] + (m==2 && y%4==0))) {
        days -= daysInMonth[m-1] + (m==2 && y%4==0);
        ++m;
    }
    const int d = days+1, h = clock/3600, mi = clock/60%60, sec = clock%60;
    if (xSemaphoreTake(rtcLock, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    bool ok = false;
    if (powerReady()) {
        int cy,cm,cd,ch,cmi,cs;
        String current = readRTC();
        bool valid = parseStamp(current,cy,cm,cd,ch,cmi,cs);
        int64_t delta = valid ?
            int64_t(target) - int64_t(seconds2000(cy,cm,cd,ch,cmi,cs)) : 0;
        if (valid && delta >= -int64_t(RTC_NTP_MAX_DRIFT_SECONDS) &&
            delta <= int64_t(RTC_NTP_MAX_DRIFT_SECONDS)) {
            ok = true; // Keep the battery-backed clock untouched.
        } else if (powerReady() && writeRTC(y,m,d,h,mi,sec)) {
            String actual = readRTC();
            if (parseStamp(actual,cy,cm,cd,ch,cmi,cs)) {
                const uint64_t received = seconds2000(cy,cm,cd,ch,cmi,cs);
                ok = received >= target && received - target <= 1;
            }
            adjusted = ok;
        }
    }
    xSemaphoreGive(rtcLock);
    return ok;
}

void initRTC() {
    rtcLock=xSemaphoreCreateMutex();

    if (!rtcLock || !Wire.begin(RTC_SDA, RTC_SCL, 100000)) {
        Serial.println("[RTC] INIT FAILED");
        return;
    }

    rtcBusReady=true;
    Wire.beginTransmission(RTC_ADDRESS);

    if (Wire.endTransmission() != 0) {

        Serial.println("[RTC] DS1307 NOT FOUND!");
        return;
    }

    Serial.println("[RTC] DS1307 DETECTED!");

    if (RTC_SET_ON_BOOT || (RTC_SET_IF_INVALID && rtcTimestamp()=="NA")) {

        if (setRTCFromCompileTime()) {
            Serial.println("[RTC] TIME SET SUCCESS!");
        } else {
            Serial.println("[RTC] TIME SET FAILED!");
        }
    }

    String timestamp = rtcTimestamp();

    if (timestamp == "NA") {

        Serial.println("[RTC] INVALID TIME!");

    } else {

        Serial.println("[RTC] READY!");
        Serial.println("[RTC] TIME: " + timestamp);
    }
}
