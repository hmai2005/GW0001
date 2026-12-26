#include "ota.h"
#include "main.h"
#include "storage.h"
#include "power.h"
#include "network.h"
#include "pipeline.h"
#include <WiFi.h>
#include <esp_system.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <string.h>
// OTA protocol: GET_FIRMWARE\n -> 8-byte magic, 4-byte BE size,
// followed by the raw application image. Local lab OTA only.

static const uint16_t OTA_PORT = GW_OTA_PORT;
static const unsigned long IDLE_TIMEOUT = 20000;
static const unsigned long TOTAL_TIMEOUT = 300000;
static const uint8_t MAGIC[8] = {'G','W','O','T','A','0','0','2'};
static bool partitionReady = false;
static String identity;
const String &otaIdentity() { return identity; }

void initOTA() {
    pinMode(OTA_BUTTON_PIN, INPUT_PULLUP);
    Serial.printf("[FW] VERSION=%s\n", FIRMWARE_VERSION);
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *target = esp_ota_get_next_update_partition(nullptr);
    partitionReady = running && target && running->address != target->address;
    esp_app_desc_t desc{};
    if (partitionReady && esp_ota_get_partition_description(running,&desc)==ESP_OK) {
        char hex[65];
        for (int i=0;i<32;i++) snprintf(hex+i*2,3,"%02x",unsigned(desc.app_elf_sha256[i]));
        identity = String("GW001-LANOTA-v1/")+String(esp_random(),HEX)+"/"+hex+"/";
    }
    if (partitionReady) {
        Serial.printf("[OTA] RUNNING=%s | NEXT=%s | MAX=%lu bytes\n",
                      running->label, target->label, (unsigned long)target->size);
    } else Serial.println("[OTA] NO INACTIVE OTA SLOT");
    Serial.println("[OTA] WIFI ONLY | LOCAL LAB MODE - NO SIGNATURE");
}

// GWOTA002: legacy raw stream. GWOTA003: 4096-byte blocks with
// cumulative receiver ACKs. App chooses 003 only after OTA2 capability.
static const uint8_t MAGIC3[8]={'G','W','O','T','A','0','0','3'};
static constexpr size_t OTA_BLOCK=4096;
static uint8_t otaBuffer[OTA_BLOCK];
static const char *readError="NONE";

static bool receiveExact(Client &client,uint8_t *buffer,size_t count,unsigned long started,size_t *received=nullptr){
    size_t done=0;
    unsigned long last=millis();
    while(done<count){
        if(!powerReady()){readError="POWER_UNSTABLE";return false;}
        if(millis()-started>=TOTAL_TIMEOUT){readError="TOTAL_TIMEOUT";return false;}
        if(millis()-last>=IDLE_TIMEOUT){readError="RX_IDLE_TIMEOUT";return false;}
        int available=client.available();
        if(available>0){
            size_t n=count-done;
            if(n>(size_t)available)n=(size_t)available;
            int got=client.read(buffer+done,n);
            if(got>0){done+=(size_t)got;if(received)*received+=(size_t)got;last=millis();continue;}
        }else if(!client.connected()){readError="TCP_DISCONNECTED";return false;}
        delay(1);
    }
    return true;
}
static void failImage(Client &client,const char *why,size_t received,size_t written,
                      bool updating,bool paced){
    Serial.printf("[OTA] ERROR=%s | RX=%lu | WRITTEN=%lu - KEEP CURRENT FW\n",
        why,(unsigned long)received,(unsigned long)written);
    if(updating){Update.printError(Serial);Update.abort();}
    if(paced&&powerReady()&&client.connected()){
        char line[96];
        snprintf(line,sizeof(line),"OTA_ERROR,%s,%lu\n",why,(unsigned long)written);
        client.print(line);
    }
    client.stop();
}

static void receiveImage(Client &client){
    if(!powerReady())return;
    const esp_partition_t *target=esp_ota_get_next_update_partition(nullptr);
    if(!target)return;
    const unsigned long started=millis();
    uint8_t header[12];
    if(client.print("GET_FIRMWARE\n")!=13){
        failImage(client,"REQUEST_WRITE",0,0,false,false);return;
    }
    if(!receiveExact(client,header,sizeof(header),started)){
        failImage(client,readError,0,0,false,false);return;
    }
    bool paced=memcmp(header,MAGIC3,8)==0;
    if(!paced&&memcmp(header,MAGIC,8)!=0){
        failImage(client,"BAD_HEADER",0,0,false,false);return;
    }
    uint32_t size=(uint32_t(header[8])<<24)|(uint32_t(header[9])<<16)|
                  (uint32_t(header[10])<<8)|header[11];
    Serial.printf("[OTA] PROTOCOL=%s | SIZE=%lu | SLOT=%lu\n",
                  paced?"ACK4K":"RAW",(unsigned long)size,(unsigned long)target->size);
    if(size<256||size>target->size){
        failImage(client,"IMAGE_SIZE",0,0,false,paced);return;
    }
    // Both protocols send the first block immediately after the header.
    size_t received=0,written=0;
    bool updating=false;
    unsigned nextProgress=10;
    while(written<size){
        size_t count=size-written<OTA_BLOCK?size-written:OTA_BLOCK;
        if(!receiveExact(client,otaBuffer,count,started,&received)){
            failImage(client,readError,received,written,updating,paced);return;
        }
        if(!updating){
            const uint8_t descriptor[]={0x32,0x54,0xcd,0xab};
            if(otaBuffer[0]!=0xe9||!otaBuffer[1]||otaBuffer[1]>16||
               otaBuffer[12]!=9||otaBuffer[13]!=0||
               memcmp(otaBuffer+32,descriptor,4)!=0){
                failImage(client,"INVALID_ESP32S3_IMAGE",received,written,false,paced);return;
            }
            if(!powerReady()){
                failImage(client,"POWER_UNSTABLE",received,written,false,paced);return;
            }
            if(!Update.begin(size,U_FLASH)){
                Update.printError(Serial);
                failImage(client,"UPDATE_BEGIN",received,written,false,paced);return;
            }
            updating=true;
        }
        if(!powerReady()){
            failImage(client,"POWER_UNSTABLE",received,written,updating,paced);return;
        }
        size_t accepted=Update.write(otaBuffer,count);
        written+=accepted;
        if(accepted!=count||Update.hasError()){
            failImage(client,"FLASH_WRITE",received,written,updating,paced);return;
        }
        unsigned pct=(unsigned)(100ULL*written/size);
        if(pct>=nextProgress){
            Serial.printf("[OTA] PROGRESS=%u%% | RX=%lu | ACCEPTED=%lu/%lu\n",
                pct,(unsigned long)received,(unsigned long)written,(unsigned long)size);
            nextProgress=(pct/10+1)*10;
        }
        if(paced){
            char ack[40];
            int len=snprintf(ack,sizeof(ack),"OTA_RX,%lu\n",(unsigned long)written);
            if(client.print(ack)!=(size_t)len){
                failImage(client,"ACK_WRITE",received,written,updating,paced);return;
            }
        }
        delay(1);
    }
    if(!powerReady()){
        failImage(client,"POWER_UNSTABLE",received,written,updating,paced);return;
    }
    if(!Update.end(false)){
        failImage(client,"ACTIVATION_FAILED",received,written,updating,paced);return;
    }
    client.print("OTA_ACTIVATED\n");
    delay(300);
    client.stop();
    Serial.println("[OTA] ACTIVATED - RESTARTING");
    ESP.restart();
}

void handleOTAButton() {
    static int rawPrev = HIGH, stable = HIGH;
    static unsigned long changed = 0, pressed = 0;
    int raw = digitalRead(OTA_BUTTON_PIN);
    unsigned long now = millis();
    if (raw != rawPrev) { rawPrev = raw; changed = now; }
    if (now - changed < OTA_DEBOUNCE || raw == stable) return;
    stable = raw;
    if (stable == LOW) {
        pressed = now;
        Serial.println("[BUTTON] PRESSED");
        return;
    }
    if (now - pressed < OTA_HOLD_TIME) {
        Serial.println("[BUTTON] SHORT PRESS - NO OTA"); return;
    }
    Serial.println("[OTA] REQUESTED VIA GPIO21");
    requestOTA();
}

// Manual Wi-Fi OTA from local USB or SW1 (port 8000).
void requestOTA() {
    if (!partitionReady || !storageReady() || !powerReady()) {
        Serial.println("[OTA] BLOCKED - CHECK POWER, SD, OTA SLOT");
        return;
    }
    IPAddress server;
    if (!server.fromString(WIFI_SERVER_IP) || server == IPAddress(0,0,0,0)) {
        Serial.println("[OTA] BAD WIFI_SERVER_IP");
        return;
    }
    if(!pausePipeline()){Serial.println("[OTA] PIPELINE NOT QUIESCENT");return;}
    struct Resume { ~Resume(){resumePipeline();} } resume;
    if(!powerReady()||!storageReady())return;
    prepareForOTA();
    bool temporary = !wifiInUse();
    if (temporary && !initWiFi()) return;
    Serial.println("[OTA] WAIT WIFI - POLLING PAUSED");
    unsigned long start=millis();
    while (!stationConnected() && millis()-start<30000 && powerReady())
        delay(20);
    if (stationConnected() && powerReady()) {
        Serial.print("[OTA] WIFI IP=");
        Serial.println(WiFi.localIP());
        WiFiClient client;
        if (client.connect(server, OTA_PORT, 3000)) receiveImage(client);
        else Serial.println("[OTA] WIFI CONNECT FAILED");
        client.stop();
    } else Serial.println("[OTA] WIFI OR POWER NOT READY");
    if (temporary) stopWiFi();
}

bool otaCanStart(){return partitionReady && storageReady() && powerReady();}

// Station OTA: Wi-Fi-only firmware transfer; TCP 5000 on the laptop Wi-Fi IP.
// Independent of the active telemetry transport; no temporary radio changes.
void requestStationWiFiOTA(){
    if(!identity.length()||!otaCanStart()||!stationConnected()||!pausePipeline()){
        Serial.println("[OTA] WIFI NOT READY OR PIPELINE BUSY");return;
    }
    struct ResumeWiFi{~ResumeWiFi(){resumePipeline();}} resume;
    if(!powerReady()||!storageReady())return;
    prepareForOTA();
    IPAddress server;
    if(!server.fromString(WIFI_SERVER_IP) || server == IPAddress(0,0,0,0)){Serial.println("[OTA] BAD WIFI_SERVER_IP");return;}
    WiFiClient client;
    if(client.connect(server,GW_APP_PORT,3000)){
        client.setNoDelay(true);
        Serial.println("[OTA] WIFI STATION");
        receiveImage(client);
    }else Serial.println("[OTA] WIFI CONNECT FAILED");
    client.stop();
}
