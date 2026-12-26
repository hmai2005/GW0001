#pragma once
#include <Arduino.h>

#define MAX_POLL 16

// Khai bao cac ham quan ly Node
uint8_t pollList(uint8_t *out);
String pollInfo();
void loadPoll();
bool setPoll(const String &ids);

// Phan tich va kiem tra danh sach Node
inline uint8_t parsePoll(const char *s,
                         uint8_t *a,
                         uint8_t maxIds) {
    uint8_t n = 0;

    while (*s) {
        if (n >= maxIds || *s < '1' || *s > '9')
            return 0;

        unsigned id = 0;

        do {
            id = id * 10 + (*s++ - '0');

            if (id > 247)
                return 0;

        } while (*s >= '0' && *s <= '9');

        for (unsigned i = 0; i < n; i++)
            if (a[i] == id)
                return 0;

        a[n++] = uint8_t(id);

        if (!*s)
            break;

        if (*s++ != '.' || !*s)
            return 0;
    }

    return n;
}