
#include "ethernet_gateway.h"
#include "main.h"
#include "rs485.h"
#include "storage.h"

#include <SPI.h>
#include <Ethernet.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <atomic>

// ==================================================
// 1. CAU HINH ETHERNET
// ==================================================

static byte mac[] = {
    0x02, 0x41, 0x8B, 0x26, 0x10, 0x20
};

static IPAddress gatewayIP(GW_BOARD_IP);
static IPAddress serverIP(GW_LAPTOP_IP);

static IPAddress subnet(GW_NETMASK);
static IPAddress noRoute(0, 0, 0, 0);

static const uint16_t SERVER_PORT = GW_APP_PORT;

// Chu ky kiem tra lien ket vat ly
static const uint32_t PHY_CHECK_MS = 500;

// Khoang cach giua hai lan thu TCP that bai
static const uint32_t TCP_RETRY_MS = 2000;

static EthernetClient client;

// ==================================================
// 2. TRANG THAI ETHERNET
// ==================================================

static bool ethernetReady = false;

static bool phyKnown = false;
static bool phyConnected = false;

static uint8_t lastPhyRegister = 0;
static uint32_t lastPhyCheck = 0;

// Trang thai ACK tu laptop
static bool serverConnected = false;
static uint32_t lastAckTime = 0;

// Trang thai rieng cho task LED; SPI/TCP chi chay o task network.
static std::atomic<bool> ledLinkUp(false);
static bool ledTaskStarted = false;
static constexpr uint32_t ETH_LED_HALF_PERIOD_MS = 250;


// Backoff khi TCP that bai
static bool tcpBackoff = false;
static uint32_t lastTcpFailure = 0;

// ==================================================
// 3. DIEU KHIEN LED GPIO6
// ==================================================

static void setEthernetLED(bool on) {
    digitalWrite(
        LED_ETH_PIN,
        on ? LOW : HIGH
    );
}

// Chi doc snapshot atomic, khong doc W5500/Socket tu task LED.
static void renderEthernetLED() {
    bool linkUp = ledLinkUp.load();
    uint32_t now = millis();
    setEthernetLED(linkUp || (now / ETH_LED_HALF_PERIOD_MS) % 2 == 0);
}

static void ethernetLedTask(void *) {
    for (;;) {
        renderEthernetLED();
        TickType_t ticks = pdMS_TO_TICKS(25);
        vTaskDelay(ticks ? ticks : 1);
    }
}

static void initEthernetIndicator() {
    ledLinkUp.store(false);
    pinMode(LED_ETH_PIN, OUTPUT);
    if (!ledTaskStarted) {
        renderEthernetLED();
        ledTaskStarted = xTaskCreate(ethernetLedTask, "eth_led", 2048,
                                     nullptr, 1, nullptr) == pdPASS;
        if (!ledTaskStarted)
            Serial.println("[LED ETH] TASK FAILED - LOOP FALLBACK");
    }
}

// Chi coi Server connected khi da nhan
// ACK hop le qua Ethernet trong 8 giay.
bool ethernetServerConnected() {

    if (!ethernetReady ||
        !phyKnown ||
        !phyConnected ||
        !serverConnected) {
        return false;
    }

    uint32_t elapsed = millis() - lastAckTime;

    return elapsed < ETH_ACK_VALID_MS;
}

void ethernetAckSuccess() {

    bool wasConnected = ethernetServerConnected();

    lastAckTime = millis();
    serverConnected = true;

    if (ethernetServerConnected()) {

        if (!wasConnected) {
            Serial.println(
                "[ETH] SERVER CONNECTED"
            );

        }
    }
}

void ethernetDisconnected() {

    bool wasConnected = serverConnected;

    serverConnected = false;

    if (wasConnected) {
        Serial.println(
            "[ETH] SERVER DISCONNECTED"
        );

    }
}

// ==================================================
// 4. RESET W5500
// ==================================================

static void resetW5500() {

    pinMode(ETH_RST, OUTPUT);

    digitalWrite(ETH_RST, LOW);
    delay(10);

    digitalWrite(ETH_RST, HIGH);
    delay(100);
}

// ==================================================
// 5. DOC COMMON REGISTER W5500
// ==================================================

// W5500 SPI frame:
// Address High
// Address Low
// Control Byte
// Data
//
// Control 0x00:
// Common Register, Read, VDM

static uint8_t readW5500Register(
    uint16_t address
) {

    SPI.beginTransaction(
        SPISettings(
            1000000,
            MSBFIRST,
            SPI_MODE0
        )
    );

    digitalWrite(ETH_CS, LOW);

    SPI.transfer(
        (uint8_t)(address >> 8)
    );

    SPI.transfer(
        (uint8_t)(address & 0xFF)
    );

    SPI.transfer(0x00);

    uint8_t value = SPI.transfer(0x00);

    digitalWrite(ETH_CS, HIGH);

    SPI.endTransaction();

    return value;
}

static uint8_t readW5500Version() {
    return readW5500Register(0x0039);
}

// ==================================================
// 6. KIEM TRA DIA CHI IP, SUBNET, MAC
// ==================================================

static void printW5500NetworkRegisters() {

    Serial.println(
        "[W5500] ===== REGISTER CHECK ====="
    );

    // ------------------------------
    // SIPR: Source IP Address
    // 0x000F - 0x0012
    // ------------------------------

    Serial.print("[W5500] SIPR=");

    for (int i = 0; i < 4; i++) {

        if (i > 0) {
            Serial.print(".");
        }

        Serial.print(
            readW5500Register(0x000F + i)
        );
    }

    Serial.println();

    // ------------------------------
    // SUBR: Subnet Mask
    // 0x0005 - 0x0008
    // ------------------------------

    Serial.print("[W5500] SUBR_RAW=");

    for (int i = 0; i < 4; i++) {

        if (i > 0) {
            Serial.print(".");
        }

        Serial.print(
            readW5500Register(0x0005 + i)
        );
    }

    Serial.println();

    // ------------------------------
    // SHAR: Source MAC Address
    // 0x0009 - 0x000E
    // ------------------------------

    Serial.print("[W5500] SHAR=");

    for (int i = 0; i < 6; i++) {

        if (i > 0) {
            Serial.print(":");
        }

        uint8_t b =
            readW5500Register(0x0009 + i);

        if (b < 0x10) {
            Serial.print("0");
        }

        Serial.print(b, HEX);
    }

    Serial.println();

    // ------------------------------
    // Cau hinh theo thu vien
    // ------------------------------

    Serial.print("[ETH] LIBRARY IP=");
    Serial.println(Ethernet.localIP());

    Serial.print("[ETH] LIBRARY SUBNET=");
    Serial.println(Ethernet.subnetMask());

    Serial.print("[ETH] LIBRARY GATEWAY=");
    Serial.println(Ethernet.gatewayIP());

    // ------------------------------
    // VERSIONR
    // ------------------------------

    Serial.printf(
        "[W5500] VERSIONR=0x%02X\n",
        readW5500Version()
    );

    Serial.println(
        "[W5500] =========================="
    );
}

// ==================================================
// 7. KIEM TRA PHYCFGR
// ==================================================

// PHYCFGR = 0x002E
//
// Bit 0: LNK
//        1 = UP
//        0 = DOWN
//
// Bit 1: SPD
//        1 = 100 Mbps
//        0 = 10 Mbps
//
// Bit 2: DPX
//        1 = Full duplex
//        0 = Half duplex

static void checkEthernetPhysical(bool force) {

    if (!ethernetReady) {
        return;
    }

    uint32_t now = millis();

    if (!force &&
        phyKnown &&
        (uint32_t)(now - lastPhyCheck)
            < PHY_CHECK_MS) {
        return;
    }

    lastPhyCheck = now;

    uint8_t phy =
        readW5500Register(0x002E);

    bool linkNow = readW5500Version()==0x04 && phy != 0xff && (phy & 0x01) != 0;

    bool changed =
        !phyKnown ||
        (linkNow != phyConnected);

    lastPhyRegister = phy;
    phyKnown = true;
    phyConnected = linkNow;

    // LED is an indication of physical Ethernet link, independent of TCP/ACK.
    ledLinkUp.store(linkNow);
    if (!ledTaskStarted) renderEthernetLED();

    if (!changed && !force) {
        return;
    }

    Serial.printf(
        "[W5500] PHYCFGR=0x%02X\n",
        lastPhyRegister
    );

    Serial.printf(
        "[W5500] PHY LINK=%s\n",
        phyConnected ? "UP" : "DOWN"
    );

    if (phyConnected) {

        Serial.printf(
            "[W5500] PHY SPEED=%s\n",
            (phy & 0x02)
                ? "100Mbps"
                : "10Mbps"
        );

        Serial.printf(
            "[W5500] PHY DUPLEX=%s\n",
            (phy & 0x04)
                ? "FULL"
                : "HALF"
        );

        Serial.println(
            "[ETH] CABLE CONNECTED"
        );
        Serial.println("[LED ETH] STEADY ON - PHY LINK UP");

        // Cho phep thu lai TCP ngay
        tcpBackoff = false;

    } else {

        Serial.println(
            "[ETH] CABLE DISCONNECTED"
        );
        Serial.println("[LED ETH] BLINK - PHY LINK DOWN");

        // Mat lien ket vat ly
        ethernetDisconnected();

        client.stop();

        tcpBackoff = false;
    }
}

// ==================================================
// 8. CAP NHAT LED VA TRANG THAI PHY
// ==================================================

void serviceEthernetLed() {
    // Network task remains sole owner of W5500 and TCP socket.
    if (ethernetReady) {
        checkEthernetPhysical(false);
        if (serverConnected && !ethernetServerConnected()) {
            if (phyConnected &&
                (uint32_t)(millis() - lastAckTime) >= ETH_ACK_VALID_MS) {
                Serial.println("[ETH] SERVER ACK EXPIRED");
            }
            ethernetDisconnected();
        }
        if (serverConnected && !client.connected()) {
            ethernetDisconnected();
        }
    }
    if (!ledTaskStarted) renderEthernetLED();
}

// Tuong thich voi code cu
void updateEthernetLED() {
    serviceEthernetLed();
}

// ==================================================
// 9. KHOI TAO ETHERNET
// ==================================================

bool initEthernet() {

    ethernetReady = false;

    phyKnown = false;
    phyConnected = false;
    lastPhyRegister = 0;
    lastPhyCheck = 0;

    serverConnected = false;
    lastAckTime = 0;

    tcpBackoff = false;
    lastTcpFailure = 0;

    // ---------------------------------
    // LED mac dinh NHAP NHAY
    // ---------------------------------

    initEthernetIndicator();

    // ---------------------------------
    // Khoi tao SPI W5500
    // ---------------------------------

    pinMode(ETH_CS, OUTPUT);
    digitalWrite(ETH_CS, HIGH);

    SPI.begin(
        ETH_SCK,
        ETH_MISO,
        ETH_MOSI,
        ETH_CS
    );

    resetW5500();

    // ---------------------------------
    // Kiem tra VERSIONR
    // ---------------------------------

    uint8_t version =
        readW5500Version();

    Serial.printf(
        "[W5500] VERSIONR=0x%02X\n",
        version
    );

    if (version != 0x04) {

        Serial.println(
            "[ETH] W5500 NOT DETECTED!"
        );

        return false;
    }

    // ---------------------------------
    // Khoi tao Ethernet
    // ---------------------------------

    Ethernet.init(ETH_CS);

    Ethernet.begin(
        mac,
        gatewayIP,
        noRoute,
        noRoute,
        subnet
    );

    if (
        Ethernet.hardwareStatus()
            != EthernetW5500 ||
        Ethernet.localIP()
            != gatewayIP
    ) {

        Serial.println(
            "[ETH] INITIALIZATION FAILED!"
        );

        return false;
    }

    client.setConnectionTimeout(500);

    ethernetReady = true;

    // ---------------------------------
    // In trang thai khoi tao
    // ---------------------------------

    Serial.println(
        "[ETH] HARDWARE READY"
    );

    Serial.print("[ETH] IP: ");
    Serial.println(Ethernet.localIP());

    Serial.print("[ETH] SERVER: ");
    Serial.print(serverIP);

    Serial.printf(
        ":%u\n",
        SERVER_PORT
    );

    Serial.println(
        "[ETH] SERVER DISCONNECTED"
    );

    Serial.println(
        "[LED ETH] BLINK - WAITING FOR PHY LINK"
    );

    // ---------------------------------
    // Kiem tra PHY va IP/MAC
    // ---------------------------------

    checkEthernetPhysical(true);

    printW5500NetworkRegisters();

    return true;
}

// ==================================================
// 10. GUI DU LIEU SD QUA ETHERNET
// ==================================================


bool ethernetLinkReady() {
    if(!ethernetReady)return false;
    checkEthernetPhysical(false);
    return phyKnown&&phyConnected;
}
void closeEthernetSession(){client.stop();ethernetDisconnected();}
bool ethernetExchange(const String &request,String &reply) {
    if(!ethernetLinkReady())return false;
    if(tcpBackoff&&millis()-lastTcpFailure<TCP_RETRY_MS)return false;
    tcpBackoff=false;
    if(!client.connected()){
        client.stop();
        Serial.println("[TCP] CONNECTING...");
        if(!client.connect(serverIP,SERVER_PORT)){
            Serial.println("[TCP] CONNECT FAILED");lastTcpFailure=millis();tcpBackoff=true;closeEthernetSession();return false;
        }
        Serial.println("[TCP] CONNECTED");
    }
    String line=request+"\n";
    if(client.print(line)!=line.length()||!readLine(client,reply,ACK_TIMEOUT)){
        lastTcpFailure=millis();tcpBackoff=true;closeEthernetSession();return false;
    }
    return true;
}
bool ethernetProbe() {
    if(!ethernetLinkReady())return false;
    EthernetClient probe;probe.setConnectionTimeout(500);
    if(!probe.connect(serverIP,SERVER_PORT)){probe.stop();return false;}
    String reply;bool ok=probe.print("PING\n")==5&&readLine(probe,reply,ACK_TIMEOUT)&&reply=="PONG";
    probe.stop();return ok;
}

bool sendBlock(const uint8_t *data,size_t size,String &reply,uint32_t &txUs,uint32_t &waitUs,bool more){
    if(!client.connected()||!ethernetLinkReady())return false;
    uint32_t start=micros();
    for(size_t i=0;i<size;){
        size_t n=size-i>1460?1460:size-i;
        if(client.write(data+i,n)!=n)return false;
        i+=n;
    }
    txUs+=micros()-start;
    if(more)return true;
    start=micros();
    bool ok=readLine(client,reply,ACK_TIMEOUT);
    waitUs+=micros()-start;
    return ok;
}
