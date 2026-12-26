#include "nodes.h"
#include <Preferences.h>

// =====================================
// 1. QUAN LY DANH SACH NODE
// =====================================

// Bao ve du lieu dung chung giua cac Task FreeRTOS
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

// Danh sach Node mac dinh: Node 1 va Node 2
static uint8_t active[MAX_POLL] = {1, 2};
static uint8_t used = 2;

// =====================================
// 2. CAP NHAT DANH SACH NODE
// =====================================
static void install(const uint8_t *a, uint8_t n) {

    portENTER_CRITICAL(&mux);

    memcpy(active, a, n);
    used = n;

    portEXIT_CRITICAL(&mux);
}

// =====================================
// 3. DOC DANH SACH NODE HIEN TAI
// =====================================
uint8_t pollList(uint8_t *out) {

    portENTER_CRITICAL(&mux);

    uint8_t n = used;
    memcpy(out, active, n);

    portEXIT_CRITICAL(&mux);

    return n;
}

// =====================================
// 4. CHUYEN DANH SACH NODE THANH CHUOI
// =====================================
String pollInfo() {

    uint8_t a[MAX_POLL];
    uint8_t n = pollList(a);

    String ids;

    for (uint8_t i = 0; i < n; i++) {

        if (i)
            ids += '.';

        ids += String(a[i]);
    }

    return ids;
}

// =====================================
// 5. KHOI PHUC DANH SACH NODE TU NVS
// =====================================
void loadPoll() {

    Preferences p;

    if (!p.begin("gw001", true))
        return;

    String text = p.getString("poll", "");

    p.end();

    uint8_t a[MAX_POLL];

    uint8_t n = parsePoll(
        text.c_str(),
        a,
        MAX_POLL
    );

    if (n)
        install(a, n);
}

// =====================================
// 6. THAY DOI VA LUU DANH SACH NODE
// =====================================
bool setPoll(const String &ids) {

    // Khong ghi lai NVS neu danh sach khong doi
    if (ids == pollInfo())
        return true;

    uint8_t a[MAX_POLL];

    uint8_t n = parsePoll(
        ids.c_str(),
        a,
        MAX_POLL
    );

    // Tu choi danh sach khong hop le
    if (!n)
        return false;

    Preferences p;

    if (!p.begin("gw001", false))
        return false;

    // Luu danh sach Node vao Flash NVS
    bool ok = p.putString("poll", ids) > 0;

    p.end();

    // Chi cap nhat danh sach khi luu thanh cong
    if (ok)
        install(a, n);

    return ok;
}