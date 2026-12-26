#include "nodes.h"
#include "network.h"
#include "adc.h"
#include "main.h"
#include "storage.h"
#include "rs485.h"
#include "ethernet_gateway.h"
#include "power.h"
#include "ota.h"
#include "rtc.h"
#include "pipeline.h"
#include <WiFi.h>
#include <Preferences.h>
#include <Ethernet.h>
#include <EthernetUdp.h>
#include <string.h>
#include <esp_system.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

static bool enabled=false;
static uint32_t lastStatus=0;
static String pendingRead, applied="0";
static String action="BOOT";

// LED WiFi GPIO5, Active LOW. Trang thai link doc tu su kien WiFi,
// khong phu thuoc TCP/PONG, SD, Serial hay toc do loop().
static std::atomic<bool> wifiLedActive(false);
static std::atomic<bool> wifiGotIP(false);
static bool wifiLedTaskStarted=false;
static constexpr uint32_t WIFI_LED_HALF_PERIOD_MS=250;

static void wifiLedEvent(WiFiEvent_t event){
    switch(event){
        case ARDUINO_EVENT_WIFI_STA_GOT_IP:
            wifiGotIP.store(true);
            break;
        case ARDUINO_EVENT_WIFI_STA_START:
        case ARDUINO_EVENT_WIFI_STA_STOP:
        case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
        case ARDUINO_EVENT_WIFI_STA_LOST_IP:
            wifiGotIP.store(false);
            break;
        default:
            break;
    }
}

static void renderWiFiLED(){
    bool on=wifiLedActive.load() &&
        (wifiGotIP.load() || (millis()/WIFI_LED_HALF_PERIOD_MS)%2==0);
    digitalWrite(LED_WIFI_PIN,on?LOW:HIGH);
}

static void wifiLedTask(void*){
    for(;;){
        renderWiFiLED();
        TickType_t ticks=pdMS_TO_TICKS(25);
        vTaskDelay(ticks?ticks:1);
    }
}

static void initWiFiIndicator(){
    wifiLedActive.store(false);
    wifiGotIP.store(false);
    pinMode(LED_WIFI_PIN,OUTPUT);
    digitalWrite(LED_WIFI_PIN,HIGH);
    WiFi.onEvent(wifiLedEvent);
    wifiLedTaskStarted=xTaskCreate(wifiLedTask,"wifi_led",2048,nullptr,1,nullptr)==pdPASS;
    if(!wifiLedTaskStarted)Serial.println("[LED WIFI] TASK FAILED - LOOP FALLBACK");
}

bool initWiFi(){
    if(!strlen(WIFI_SSID) || String(WIFI_SSID)=="YOUR_LAB_WIFI"){
        Serial.println("[WIFI] Configure GW_Config.h");return false;
    }
    if(enabled)return true;
    wifiGotIP.store(false);
    wifiLedActive.store(true);
    WiFi.persistent(false);
    if(!WiFi.mode(WIFI_STA)){wifiLedActive.store(false);return false;}
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID,WIFI_PASSWORD);enabled=true;return true;
}
void stopWiFi(){
    wifiLedActive.store(false);
    wifiGotIP.store(false);
    WiFi.setAutoReconnect(false);WiFi.disconnect(true,false);WiFi.mode(WIFI_OFF);
    enabled=(WiFi.getMode()!=WIFI_OFF);
}
bool stationConnected(){return enabled&&WiFi.status()==WL_CONNECTED&&WiFi.localIP()!=IPAddress(0,0,0,0);}

void printWiFiStatus(){
    Serial.printf("[WIFI] RADIO=%s | LINK=%s\n",enabled?"ON":"OFF",stationConnected()?"UP":"DOWN");
    if(stationConnected())Serial.println(WiFi.localIP());
}
// Both transport sockets are owned by the network loop. Ethernet wins
// whenever its physical link is up. Wi-Fi must be explicitly enabled.
static WiFiClient wifiClient;
static bool activeWifi=false;
static uint32_t lastWifiAttempt=0;
static bool wifiBackoff=false;
static void closeWiFiSession(){wifiClient.stop();}
static void closeActive(){if(activeWifi)closeWiFiSession();else closeEthernetSession();}
static void selectTransport(){
    bool next=!ethernetLinkReady() && stationConnected();
    if(next!=activeWifi){
        closeEthernetSession();closeWiFiSession();
        activeWifi=next;wifiBackoff=false;
        lastStatus=millis()-2000UL;
        Serial.printf("[NET] ACTIVE=%s\n",activeWifi?"WIFI":"ETH");
    }
}
static bool wifiReadLine(String &reply){
    reply="";
    uint32_t start=millis();
    while(millis()-start<ACK_TIMEOUT){
        while(wifiClient.available()){
            int c=wifiClient.read();
            if(c<0)break;
            if(c=='\n'){reply.trim();return true;}
            if(c!='\r'){if(reply.length()>=512)return false;reply+=(char)c;}
        }
        if(!wifiClient.connected())return false;
        delay(1);
    }
    return false;
}
static bool wifiExchange(const String &msg,String &reply){
    if(!stationConnected())return false;
    if(wifiBackoff && millis()-lastWifiAttempt<2000UL)return false;
    if(!wifiClient.connected()){
        wifiClient.stop();
        IPAddress server;
        if(!server.fromString(WIFI_SERVER_IP))return false;
        if(!wifiClient.connect(server,GW_APP_PORT,1500)){
            lastWifiAttempt=millis();wifiBackoff=true;return false;
        }
        wifiClient.setNoDelay(true);wifiBackoff=false;
        Serial.println("[TCP WIFI] CONNECTED");
    }
    String line=msg+"\n";
    if(wifiClient.print(line)!=line.length()||!wifiReadLine(reply)){
        closeWiFiSession();lastWifiAttempt=millis();wifiBackoff=true;return false;
    }
    return true;
}
static bool exchange(const String &msg,String &reply){
    return activeWifi?wifiExchange(msg,reply):ethernetExchange(msg,reply);
}
static void ackActive(){if(!activeWifi)ethernetAckSuccess();}
static bool sendActiveBlock(const uint8_t *data,size_t size,String &reply,
                            uint32_t &txUs,uint32_t &waitUs,bool more){
    if(!activeWifi)return sendBlock(data,size,reply,txUs,waitUs,more);
    if(!stationConnected()||!wifiClient.connected())return false;
    uint32_t start=micros();
    for(size_t i=0;i<size;){
        size_t n=size-i>1460?1460:size-i;
        if(wifiClient.write(data+i,n)!=n)return false;
        i+=n;
    }
    txUs+=micros()-start;
    if(more)return true;
    start=micros();bool ok=wifiReadLine(reply);waitUs+=micros()-start;
    return ok;
}
bool wifiInUse(){return enabled;}
// Persist only the user's explicit radio preference, not temporary OTA Wi-Fi.
static void rememberRadio(){
    if(!powerReady())return;
    Preferences pref;
    if(pref.begin("gw-net",false)){
        if(pref.getBool("wifi_on",false)!=enabled)pref.putBool("wifi_on",enabled);
        pref.end();
    }
}
void initNetwork(){
    initWiFiIndicator();stopWiFi();
    Preferences pref;
    bool remembered=false;
    if(pref.begin("gw-net",false)){remembered=pref.getBool("wifi_on",false);pref.end();}
    Serial.printf("[NET] WIFI RESTORE=%s\n",remembered?"ON":"OFF");
    if(remembered && !initWiFi())Serial.println("[NET] WIFI RESTORE FAILED - CHECK CONFIG");
    Serial.println("[NET] ETHERNET PRIORITY / WIFI BACKUP");
}
// NTP over the existing wired LAN. No Wi-Fi, DNS, Internet or app changes.
#ifndef RTC_NTP_SERVER_IP
#define RTC_NTP_SERVER_IP GW_LAPTOP_IP
#endif
#ifndef RTC_NTP_SYNC_PERIOD_MS
#define RTC_NTP_SYNC_PERIOD_MS 21600000UL // 6 hours
#endif
#ifndef RTC_NTP_RETRY_MS
#define RTC_NTP_RETRY_MS 30000UL
#endif
static_assert(RTC_NTP_SYNC_PERIOD_MS > 0 && RTC_NTP_SYNC_PERIOD_MS < 0x80000000UL,
              "NTP sync period out of range");
static_assert(RTC_NTP_RETRY_MS > 0 && RTC_NTP_RETRY_MS < 0x80000000UL,
              "NTP retry period out of range");

static constexpr uint16_t NTP_PORT = 123, NTP_LOCAL_PORT = 2390;
static constexpr uint32_t NTP_TIMEOUT_MS = 1500;
static const IPAddress ntpServer(RTC_NTP_SERVER_IP);
static EthernetUDP ntpUdp;
static bool ntpWaiting = false, ntpLink = false;
static uint32_t ntpDue = 0, ntpSent = 0;
static uint8_t ntpNonce[8];

static uint32_t ntpBE32(const uint8_t *p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

// Pure packet validator. NTP seconds wrap in 2036; accept dates 2020..2099,
// limited to dates the DS1307 can represent in UTC+7.
static bool decodeNtp(const uint8_t *p, size_t len, const uint8_t *nonce,
                      uint32_t elapsedMs, uint64_t &utc) {
    if (len < 48 || elapsedMs > NTP_TIMEOUT_MS) return false;
    uint8_t version = (p[0] >> 3) & 7;
    if ((p[0] >> 6) == 3 || (p[0] & 7) != 4 ||
        (version != 3 && version != 4) || p[1] == 0 || p[1] > 15 ||
        memcmp(p+24,nonce,8) != 0) return false;
    const uint32_t sec = ntpBE32(p+40), frac = ntpBE32(p+44);
    if (sec == 0 && frac == 0) return false;
    static constexpr uint64_t NTP_UNIX = 2208988800ULL;
    static constexpr uint64_t UNIX_2020 = 1577836800ULL;
    uint64_t full = sec;
    if (full < NTP_UNIX + UNIX_2020) full += 4294967296ULL;
    // Round to the nearest RTC second, with a small LAN latency estimate.
    uint64_t fractionalMs = (uint64_t(frac)*1000ULL) >> 32;
    utc = full - NTP_UNIX + (fractionalMs + elapsedMs/2 + 500)/1000;
    return utc >= UNIX_2020 && utc < 4102444800ULL - 7ULL*3600;
}

static void stopNtp() {
    if (ntpWaiting) ntpUdp.stop();
    ntpWaiting = false;
}

static void finishNtp(uint32_t interval, const char *message) {
    stopNtp();
    ntpDue = millis() + interval;
    if (message) Serial.println(message);
}

// Owned by the same loop as all W5500 TCP operations.
// No busy waiting for an NTP response; normal TCP, RS485 and SD tasks continue.
static void serviceRtcNtp() {
    if (!powerReady() || !ethernetLinkReady()) {
        stopNtp();
        ntpLink = false;
        return;
    }
    uint32_t now = millis();
    if (!ntpLink) {
        ntpLink = true;
        ntpDue = now; // immediate check after boot, cable reconnect or power recovery
    }

    if (ntpWaiting) {
        uint32_t elapsed = now - ntpSent;
        if (elapsed > NTP_TIMEOUT_MS) {
            finishNtp(RTC_NTP_RETRY_MS, "[RTC] NTP TIMEOUT - KEEP RTC");
            return;
        }
        int len = ntpUdp.parsePacket();
        if (len <= 0) return;

        uint8_t packet[48];
        uint64_t utc = 0;
        // Reject a spoofed/mismatched reply, unsynchronized source or KoD.
        bool valid = len >= int(sizeof(packet)) &&
            ntpUdp.remoteIP() == ntpServer && ntpUdp.remotePort() == NTP_PORT &&
            ntpUdp.read(packet,sizeof(packet)) == int(sizeof(packet)) &&
            decodeNtp(packet,sizeof(packet),ntpNonce,elapsed,utc);
        // Close this socket before doing anything else; TCP has its own socket.
        stopNtp();
        bool adjusted = false;
        if (!valid) {
            finishNtp(RTC_NTP_RETRY_MS,"[RTC] NTP INVALID REPLY - KEEP RTC");
        } else if (!syncRTCFromNtp(utc,adjusted)) {
            finishNtp(RTC_NTP_RETRY_MS,"[RTC] NTP RTC CHECK/WRITE FAILED");
        } else {
            finishNtp(RTC_NTP_SYNC_PERIOD_MS,nullptr);
            Serial.println(String(adjusted ? "[RTC] NTP SYNC OK | " :
                                             "[RTC] NTP ALREADY OK | ") + rtcTimestamp());
        }
        return;
    }

    if (int32_t(now - ntpDue) < 0) return;
    if (!ntpUdp.begin(NTP_LOCAL_PORT)) {
        finishNtp(RTC_NTP_RETRY_MS,"[RTC] NTP SOCKET UNAVAILABLE - KEEP RTC");
        return;
    }
    ntpWaiting = true; // socket is open; close on any failure
    uint8_t request[48] = {};
    request[0] = 0x23; // LI=0, VN=4, mode=3 (client)
    request[2] = 4;    // poll exponent
    request[3] = 0xEC; // precision exponent -20
    esp_fill_random(ntpNonce,sizeof(ntpNonce));
    ntpNonce[0] |= 1; // never send a zero transmit token
    memcpy(request+40,ntpNonce,sizeof(ntpNonce));
    ntpSent = millis();
    if (!powerReady() || !ntpUdp.beginPacket(ntpServer,NTP_PORT) ||
        ntpUdp.write(request,sizeof(request)) != sizeof(request) ||
        !ntpUdp.endPacket()) {
        finishNtp(RTC_NTP_RETRY_MS,"[RTC] NTP SEND FAILED - KEEP RTC");
        return;
    }
    Serial.println(String("[RTC] NTP REQUEST -> ")+ntpServer.toString()+":123");
}

void serviceNetwork(){
    serviceEthernetLed();
    selectTransport();
    if(!wifiLedTaskStarted)renderWiFiLED();
    serviceRtcNtp();
}

static String aiRequest;
static bool responseAction(const String &reply){
    pendingRead="";aiRequest="";
    if(reply.startsWith("AIREAD,")){aiRequest=reply;return true;}
    if(reply=="OK")return true;
    if(!powerReady())return false;
    if(reply.startsWith("POLL,")){action=setPoll(reply.substring(5))?"POLL_OK":"POLL_FAIL";return true;}
    if(reply.startsWith("READ,")||reply.startsWith("READX,")||reply.startsWith("READB,")||reply.startsWith("READW,")){pendingRead=reply;return true;}
    if(!reply.startsWith("RADIO,"))return false;
    int n=reply.indexOf(',',6);
    if(n!=22)return false;
    String id=reply.substring(6,n),target=reply.substring(n+1);
    if(target!="ON"&&target!="OFF")return false;
    if(applied!=id){
        if(target=="OFF"){closeWiFiSession();stopWiFi();action=enabled?"RADIO_OFF_FAILED":"RADIO_OFF";}
        else action=initWiFi()?"RADIO_ON":"WIFI_CONFIG_ERROR";
        rememberRadio();
        applied=id;
        lastStatus=millis()-2000UL;
    }
    return true;
}
static void heartbeat(){
    uint32_t now=millis();
    if(now-lastStatus<2000)return;
    lastStatus=now;
    StorageStatus st=storageStatus();
    String msg=String("STATUS,GW001,")+(activeWifi?"WIFI":"ETH")+",-1,"+FIRMWARE_VERSION+","+String(st.seq)+","+String(st.ack)+","+
        String(st.pending)+","+(st.ready?"1":"0")+","+powerStatusFields()+","+
        (otaCanStart()?"1":"0")+","+storageTimestamp()+","+(activeWifi?WiFi.localIP():Ethernet.localIP()).toString()+","+otaIdentity()+"B16_W4_OTA2_WIFIOTA_"+action+"~X:"+pollInfo()+analogInfo();
    ADCReading a;
    if(getADCReading(a))msg+=","+String(a.inputMv[0])+","+String(a.inputMv[1])+","+String(a.adcMv[0])+","+String(a.adcMv[1]);
    else msg+=",-1,-1,-1,-1";
    msg+=dashboardFiles();
    bool up=stationConnected();
    msg+=","+applied+","+(enabled?"1":"0")+","+(up?"1":"0")+",";
    msg+=up?WiFi.localIP().toString():String("0.0.0.0");
    String reply;
    if(powerReady() && exchange(msg,reply)){
        // The control command can arrive over either telemetry path.
        // The firmware image itself is ALWAYS downloaded via Wi-Fi.
        if(reply=="OTA,WIFI"){
            action="OTA_FAILED";
            if(!otaCanStart() || !stationConnected()){
                Serial.println("[OTA] BLOCKED - CHECK WIFI, POWER, SD, OTA SLOT");
                return;
            }
            requestStationWiFiOTA();
            return;
        }
        if(reply=="OTA,LAN"){
            Serial.println("[OTA] ETHERNET OTA DISABLED - USE WIFI");
            action="OTA_FAILED";
            return;
        }
        if(responseAction(reply))ackActive();else closeActive();
    }
}
void serviceFileTransfer(){
    static bool cursorOpen=false;
    if(!pendingRead.length()||!powerReady()){
        if(cursorOpen){endFileRead();cursorOpen=false;}
        return;
    }
    unsigned int idx=0;unsigned long pos=0,limit=0;
    char id[17]={};int used=0;
    String cmd=pendingRead;pendingRead="";
    bool window=cmd.startsWith("READW,");
    bool burst=window||cmd.startsWith("READB,");
    bool fast=burst||cmd.startsWith("READX,");
    if(fast)cmd=String("READ,")+cmd.substring(6);
    if(sscanf(cmd.c_str(),"READ,%16[0-9a-f],%u,%lu,%lu%n",id,&idx,&pos,&limit,&used)!=4 ||
        used!=(int)cmd.length()||strlen(id)!=16||idx>=5||pos>=limit)return;
    if(fast){
        // Up to four blocks, one buffer. Yield earlier when SD or W5500 is slow.
        static uint8_t frame[64+16384];
        static uint32_t sdUs,txUs,waitUs,blocks;
        static String transfer;
        if(transfer!=id || !pos){
            transfer=id;sdUs=txUs=waitUs=blocks=0;
        }
        uint32_t began=millis();
        for(unsigned part=0;part<4;++part){
            uint32_t t=micros();
            size_t count=readBlock(idx,pos,limit,frame+64,burst?16384:4096);
            sdUs+=micros()-t;
            cursorOpen=count&&pos+count<limit;
            if(!powerReady()){endFileRead();cursorOpen=false;return;}
            bool more=window&&cursorOpen&&part<3&&millis()-began<90UL;
            char header[64];
            int len=snprintf(header,sizeof(header),"%s,GW001,%s,%lu,%u\n",more?"PART":"BIN",id,pos,(unsigned)count);
            if(len<=0||len>=int(sizeof(header))){closeActive();return;}
            uint8_t *start=frame+64-len;
            memcpy(start,header,len);
            String reply;
            if(!sendActiveBlock(start,count+len,reply,txUs,waitUs,more)){
                endFileRead();cursorOpen=false;closeActive();return;
            }
            ++blocks;pos+=count;
            if(more)continue;
            if(!responseAction(reply)){endFileRead();cursorOpen=false;closeActive();return;}
            ackActive();
            if(!pendingRead.length()&&cursorOpen){endFileRead();cursorOpen=false;}
            if(!count||pos>=limit||blocks>=32||!pendingRead.length()){
                Serial.printf("[SDTX] offset=%lu blocks=%lu SD=%lu ms TX=%lu ms WAIT=%lu ms\n",
                    pos,(unsigned long)blocks,(unsigned long)(sdUs/1000),
                    (unsigned long)(txUs/1000),(unsigned long)(waitUs/1000));
                sdUs=txUs=waitUs=blocks=0;
            }
            break;
        }
        return;
    }
    String chunk=dashboardRead(idx,pos,limit),reply;
    if(powerReady()&&exchange(String("FILE,GW001,")+id+","+String(pos)+","+chunk,reply)){
        if(!responseAction(reply))closeActive();
    }
}
// During a warning no SD access or Wi-Fi changes. Report measured ADC, including 0.
static void reportPower(){
    static uint32_t last=0;
    if(millis()-last<500UL)return;
    last=millis();
    String reply,fields;
    if(!currentPowerFields(fields))return;
    if(exchange(String("POWER,GW001,")+fields,reply)){
        if(reply=="OK")ackActive();else closeActive();
    }
}
static bool sendEvent(){
    static PowerEvent event{};
    static bool pending=false;
    static uint32_t boot=esp_random(), serial=0;
    if(!pending){if(!takePowerEvent(event))return false;pending=true;serial++;}
    String id=String(boot,HEX)+"-"+String(serial);
    String packet=String("EVENT,GW001,")+id+","+
        (event.warning?"POWER_WARNING":"POWER_RECOVERED")+","+
        String(event.uptime)+","+String(event.mv);
    String reply;
    if(exchange(packet,reply)){
        if(reply=="EVENT_ACK,GW001,"+id){pending=false;ackActive();}
        else closeActive();
    }
    return pending; // retry next cycle if unavailable
}
void sendPendingDataSelected(){
    // Always attempt a power event before ordinary traffic.
    if(sendEvent())return;
    if(!powerReady()){pendingRead="";reportPower();return;}
    heartbeat();
    selectTransport();
    String row,reply;
    static unsigned long liveAck[247]={0,0};
    static int firstNode=1;
    // Latest committed record per node, independent of durable backlog ACK.
    uint8_t ids[MAX_POLL];int nNodes=pollList(ids);
    for(int i=0;i<nNodes;i++){
        if(!powerReady())return;
        int node=ids[(firstNode-1+i)%nNodes];unsigned long seq;
        if(!storageLatest(node,row,seq)||seq<=liveAck[node-1])continue;
        if(!exchange("LIVE,GW001,"+row,reply))return;
        if(reply!="LIVE_ACK,GW001,"+String(seq)){closeActive();return;}
        liveAck[node-1]=seq;ackActive();
    }
    firstNode=firstNode%nNodes+1;
    if(!powerReady())return;
    PendingBatch batch;
    if(readPendingBatch(batch)){
        String packet="BATCH,GW001,"+batch.payload;
        if(!exchange(packet,reply))return;
        String expected="ACKB,GW001,"+String(batch.lastSeq)+","+String(batch.rows);
        if(reply!=expected){Serial.println("[ACKB] INVALID - RETRY");closeActive();return;}
        if(saveBatchAck(batch))ackActive();
    }

    if(aiRequest.length()&&powerReady()){
        unsigned long pos=0,limit=0;
        int used=0;
        String request=aiRequest;aiRequest="";
        if(sscanf(request.c_str(),"AIREAD,%lu,%lu%n",&pos,&limit,&used)!=2||used!=(int)request.length())return;
        String block=analogBlock(pos,limit);
        if(block.length()&&powerReady()&&exchange(block,reply)){
            if(!responseAction(reply))closeActive();
        }
    }
}

// Maintenance console for the Wi-Fi backup path.
void handleConsole(){
    static char cmd[48];
    static size_t pos=0;
    static bool overflow=false;
    for(int n=0;n<64 && Serial.available();++n){
        int c=Serial.read();
        if(c<0)return;
        if(c=='\r')continue;
        if(c!='\n'){
            if(pos<sizeof(cmd)-1)cmd[pos++]=char(c);else overflow=true;
            continue;
        }
        cmd[pos]=0;
        if(!overflow){
            if(!strcmp(cmd,"STATUS")){
                Serial.printf("[NET] %s SD=%u ACK=%lu BUILD=%s\n",activeWifi?"WIFI":"ETH",storageReady(),storageLastAck(),GW_BUILD_ID);
                printPower();printWiFiStatus();
                Serial.println(String("[RTC] TIME: ")+rtcTimestamp());
            }else if(!strcmp(cmd,"POWER"))printPower();
            else if(!strcmp(cmd,"MODE WIFI") && powerReady()){
                action=initWiFi()?"RADIO_ON":"WIFI_CONFIG_ERROR";rememberRadio();
            }else if(!strcmp(cmd,"MODE ETH")){
                closeWiFiSession();stopWiFi();action=enabled?"RADIO_OFF_FAILED":"RADIO_OFF";rememberRadio();
            }else if(!strcmp(cmd,"OTA WIFI"))requestOTA();
        }
        overflow=false;pos=0;
    }
}

void prepareForOTA(){
    stopNtp();
    ntpLink=false;
    aiRequest="";
    pendingRead="";
    closeEthernetSession();closeWiFiSession();
    lastStatus=millis()-2000UL;
}
