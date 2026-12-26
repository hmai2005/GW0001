#include "rs485.h"
#include "storage.h"
#include "rtc.h"
#include "rtu.h"

// 9600 baud, 8E1: 11 bit/ky tu, t3.5 ~ 4.01 ms.
static constexpr uint32_t FRAME_GAP_US = 4200;
static HardwareSerial &RS485=Serial1;
static constexpr bool RTU_VERBOSE = false;

// Hien thi HEX sau khi ket thuc giao dich, khong chen log khi dang truyen.
static void printFrame(const char *label, const uint8_t *data, size_t length) {
    Serial.print(label);
    for (size_t i = 0; i < length; ++i) {
        Serial.printf("%02X ", static_cast<unsigned>(data[i]));
    }
    Serial.println();
}

void initRS485() {
    pinMode(RS485_DIR, OUTPUT);
    digitalWrite(RS485_DIR, LOW);

    RS485.begin(9600, SERIAL_8E1, RS485_RX, RS485_TX);

    Serial.printf("[RS485] UART1 | TX=%d | RX=%d | DIR=%d\n",
                  RS485_TX, RS485_RX, RS485_DIR);
    Serial.printf("[RS485] BAUD=%lu | 8E1 | TIMEOUT=%lu ms\n",
                  (unsigned long)RS485.baudRate(),
                  (unsigned long)RS485_TIMEOUT);
    Serial.println("[RS485] MODBUS RTU READY - RX MODE");
}

// Ham dung chung cho TCP, giu nguyen tu firmware goc.
bool readLine(Stream &port,String &line,unsigned long timeout) {
    line=""; unsigned long start=millis(); bool overflow=false;
    while(millis()-start<timeout) {
        while(port.available() && millis()-start<timeout) {
            int c=port.read(); if(c=='\r') continue;
            if(c=='\n') return !overflow && line.length()>0;
            if(line.length()<512) line+=(char)c; else overflow=true;
        }
        delay(1);
    }
    return false;
}

bool pollNode(int node, Sample &sample) {
    // Read Input Registers: dia chi 0, doc 2 thanh ghi.
    uint8_t q[8] = {(uint8_t)node, 0x04, 0x00, 0x00,
                    0x00, 0x02, 0x00, 0x00};
    appendCRC(q, 6);

    // Xoa du lieu cu, dam bao khoang lang bus truoc khi gui.
    digitalWrite(RS485_DIR, LOW);
    const uint32_t clearStart=micros();
    while (RS485.available()) {
        if ((uint32_t)(micros()-clearStart)>FRAME_GAP_US) return false;
        RS485.read();
    }
    delayMicroseconds(FRAME_GAP_US);

    // Gui dung nhu sketch test RS485 doc lap.
    digitalWrite(RS485_DIR, HIGH);
    delayMicroseconds(100);
    size_t sent = RS485.write(q, sizeof(q));
    RS485.flush(true);
    digitalWrite(RS485_DIR, LOW);

    if (sent != sizeof(q)) {
        printFrame("[RTU TX REQUEST] ", q, sizeof(q));
        Serial.printf("[RTU] NODE=%d TX FAILED | SENT=%u/8\n",
                      node, (unsigned)sent);
        return false;
    }

    // Cho ban tin phan hoi; khong in Serial truoc khi nhan xong.
    uint8_t r[256];
    size_t n = 0;
    bool overflow = false;
    uint32_t start = millis();
    uint32_t lastByte = micros();

    while ((uint32_t)(millis() - start) < RS485_TIMEOUT) {
        while (RS485.available() &&
               (uint32_t)(millis() - start) < RS485_TIMEOUT) {
            int v = RS485.read();
            if (v < 0) break;

            if (n < sizeof(r)) {
                r[n++] = (uint8_t)v;
            } else {
                overflow = true;
            }
            lastByte = micros();
        }

        if (n > 0 && (uint32_t)(micros() - lastByte) >= FRAME_GAP_US) {
            break;
        }
        delay(1);
    }

    const uint32_t elapsed = millis() - start;

    if (RTU_VERBOSE || n != 9) {
        printFrame("[RTU TX] ", q, sizeof(q));
        Serial.printf("[RTU] NODE=%d | TX_BYTES=%u | RX_BYTES=%u | WAIT=%lu ms\n",
                      node, (unsigned)sent, (unsigned)n, (unsigned long)elapsed);
    }

    if (n == 0) {
        Serial.printf("[RTU] NODE %d TIMEOUT - NO RX BYTES\n", node);
        return false;
    }

    if (RTU_VERBOSE || n != 9) printFrame("[RTU RX] ", r, n);

    if (overflow) {
        Serial.println("[RTU] RX OVERFLOW");
        return false;
    }
    if (n < 4) {
        Serial.println("[RTU] INCOMPLETE FRAME");
        return false;
    }
    if (!validCRC(r, n)) {
        Serial.println("[RTU] CRC INVALID");
        return false;
    }
    if (r[0] != (uint8_t)node) {
        Serial.println("[RTU] WRONG NODE ID");
        return false;
    }
    if (n == 5 && r[1] == 0x84) {
        Serial.printf("[RTU] NODE %d EXCEPTION=0x%02X\n",
                      node, (unsigned)r[2]);
        return false;
    }
    if (n != 9 || r[1] != 0x04 || r[2] != 4) {
        Serial.println("[RTU] INVALID LENGTH/FUNCTION");
        return false;
    }

    // 2 thanh ghi: nhiet do signed, do am unsigned; he so 100.
    int16_t t = (int16_t)((r[3] << 8) | r[4]);
    uint16_t h = (r[5] << 8) | r[6];

    if (h > 10000) {
        Serial.println("[RTU] INVALID HUMIDITY");
        return false;
    }

    sample.node = node;
    sample.uptime = millis();
    sample.temperature = t;
    sample.humidity = h;
    String stamp = rtcTimestamp();
    stamp.toCharArray(sample.stamp, sizeof(sample.stamp));
    return true;
}
