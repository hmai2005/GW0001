#include "GW_Config.h"
#include "adc.h"
#include "rtc.h"
#include <esp_system.h>
#include <ctype.h>
#include "storage.h"
#include <SPI.h>
#include <SD.h>
#include <math.h>
#include <limits.h>
#include <freertos/semphr.h>
#include "power.h"
static SPIClass sdSPI(HSPI);
static const char *paths[]={"/gateway_test.csv","/gateway_v2.csv"};
static const char *legacyAck="/ack_test.txt", *journal="/ack_v2.txt";
static const char *headers[]={"node_id,seq,uptime_ms,temp_c,humidity","node_id,seq,uptime_ms,temp_c,humidity,timestamp"};
static bool ready=false;
static unsigned long lastSeq=0,lastAck=0,count=0;
static size_t offset=0;
static SemaphoreHandle_t mutex=nullptr;
struct Lock {
    bool ok;
    Lock():ok(mutex && xSemaphoreTake(mutex,portMAX_DELAY)==pdTRUE){}
    ~Lock(){ if(ok)xSemaphoreGive(mutex); }
};
static String latestRows[247], latestStamp="NA";
static unsigned long latestSeq[247]={0,0};
static uint32_t latestMs[247]={0,0};
static uint8_t source=0;
StorageStatus storageStatus(){Lock l; return l.ok?StorageStatus{ready,lastSeq,lastAck,count}:StorageStatus{false,0,0,0};}
bool storageReady(){return storageStatus().ready;}
unsigned long storageLastSeq(){return storageStatus().seq;}
unsigned long storageLastAck(){return storageStatus().ack;}
unsigned long storagePending(){return storageStatus().pending;}
String storageTimestamp(){Lock l;return l.ok?latestStamp:String("NA");}
bool storageLatest(int node,String &row,unsigned long &seq){
    Lock l;if(!l.ok||node<1||node>247||!latestSeq[node-1])return false;
    if ((uint32_t)(millis()-latestMs[node-1]) >= 8000UL) { latestSeq[node-1]=0; return false; }
    row=latestRows[node-1];seq=latestSeq[node-1];return true;
}
static bool fail(const char *msg){Serial.printf("[SD] %s\n",msg);ready=false;return false;}
// All access to the read cursor (including invalidation by writers) holds Lock.
static File streamFile;
static const char *streamPath=nullptr;
static void dropCursor(const char *path=nullptr){
    if(streamPath && (!path || strcmp(streamPath,path)==0)){
        streamFile.close();streamPath=nullptr;
    }
}
void endFileRead(){Lock l;if(l.ok)dropCursor();}
static bool append(const char *path,const String &line) {
    dropCursor(path);
    File f=SD.open(path,FILE_APPEND); if(!f)return false;
    String data=line+"\n"; size_t n=f.print(data); f.flush(); f.close(); return n==data.length();
}
// Cannot silently accept torn final lines.
static bool readRow(File &f,String &line) {
    line=""; while(f.available()) { int c=f.read(); if(c<0)return false;
        if(c=='\n'){line.trim();return true;} if(line.length()>=199)return false; line+=(char)c;
    } return false;
}
static bool parse(const String &row,uint8_t file,unsigned long &seq) {
    int node,used=0; unsigned long up; float t,h;
    int n=sscanf(row.c_str(),"%d,%lu,%lu,%f,%f%n",&node,&seq,&up,&t,&h,&used);
    if(n!=5||node<1||node>247||seq==0||!isfinite(t)||!isfinite(h)||h<0||h>100)return false;
    if(file==0)return used==(int)row.length();
    return row.charAt(used)==',' && (row.substring(used+1)=="NA"||row.substring(used+1).length()==25);
}
static bool restoreFull(){
    lastSeq=lastAck=count=0; source=1; offset=0;
    for(auto &seq:latestSeq)seq=0;latestStamp="NA";
    unsigned long checkpointOffset=0; int checkpointFile=-1;
    for(int k=0;k<2;k++){
        const char *path=k?journal:legacyAck; if(!SD.exists(path))continue;
        File f=SD.open(path,FILE_READ); if(!f)return fail("ACK OPEN FAILED");
        while(f.available()){
            String line; if(!readRow(f,line))return fail("ACK INCOMPLETE: preserve files");
            if(!line.length())continue;
            unsigned long seq=0,pos=0; int idx=-1,used=0;
            int n=k?sscanf(line.c_str(),"%lu,%d,%lu%n",&seq,&idx,&pos,&used):sscanf(line.c_str(),"%lu%n",&seq,&used);
            if(n!=(k?3:1)||used!=(int)line.length()||seq<lastAck||(k&&(idx<0||idx>1||pos==0)))return fail("ACK INVALID");
            lastAck=seq; checkpointFile=idx; checkpointOffset=pos;
        } f.close();
    }
    bool found=false,ackFound=lastAck==0;
    for(uint8_t i=0;i<2;i++){
        if(!SD.exists(paths[i]))continue;
        File f=SD.open(paths[i],FILE_READ); if(!f)return fail("CSV OPEN FAILED");
        while(f.available()){
            size_t start=f.position(); String line; if(!readRow(f,line))return fail("CSV INCOMPLETE: preserve files");
            if(!line.length()||line==headers[i])continue;
            unsigned long seq;
            if(!parse(line,i,seq)||seq<=lastSeq)return fail("CSV INVALID OR SEQUENCE CONFLICT");
            lastSeq=seq;
            if(seq==lastAck){
                ackFound=true;
                if(checkpointFile>=0 && (checkpointFile!=i || checkpointOffset!=f.position()))return fail("CHECKPOINT OFFSET MISMATCH");
            }
            if(seq>lastAck){count++; if(!found){source=i;offset=start;found=true;}}
            if(lastSeq%500==0){Serial.printf("[SD] RESTORE SEQ=%lu\n",lastSeq);delay(1);}
        }
        if(i==1&&!found)offset=f.position();
        f.close();
    }
    if(!ackFound||lastAck>lastSeq)return fail("ACK NOT FOUND IN LOG");
    Serial.printf("[SD] LAST_SEQ=%lu | LAST_ACK=%lu | PENDING=%lu | OFFSET=%lu\n",lastSeq,lastAck,count,(unsigned long)offset);
    return true;
}
// Read a complete line ending exactly at end, without scanning the prefix.
static bool rowEndingAt(File &f,size_t end,String &row){
    if(!end||end>f.size()||!f.seek(end-1)||f.read()!='\n')return false;
    size_t start=end>201?end-201:0;
    if(!f.seek(start))return false;
    size_t lineStart=start;
    bool boundary=start==0;
    for(size_t p=start;p<end-1;p++){
        int c=f.read();if(c<0)return false;
        if(c=='\n'){lineStart=p+1;boundary=true;}
    }
    return boundary&&f.seek(lineStart)&&readRow(f,row)&&f.position()==end;
}
// Fast recovery trusts acknowledged history, but verifies the checkpoint
// against the actual CSV record and validates every unacknowledged row.
static bool restoreFast(){
    File j=SD.open(journal,FILE_READ);
    String line;
    if(!j||!rowEndingAt(j,j.size(),line))return false;
    unsigned long ack=0,pos=0;int idx=-1,used=0;
    if(sscanf(line.c_str(),"%lu,%d,%lu%n",&ack,&idx,&pos,&used)!=3||
       used!=(int)line.length()||!ack||idx<0||idx>1||!pos)return false;
    j.close();
    unsigned long seq=0;
    File anchor=SD.open(paths[idx],FILE_READ);
    if(!anchor||!rowEndingAt(anchor,pos,line)||!parse(line,idx,seq)||seq!=ack)return false;
    anchor.close();
    unsigned long tailSeq=ack,pending=0;
    uint8_t nextSource=idx;size_t nextOffset=pos;
    for(uint8_t i=idx;i<2;i++){
        File f=SD.open(paths[i],FILE_READ);
        if(!f)return false;
        if(i==idx&&!f.seek(pos))return false;
        while(f.available()){
            size_t start=f.position();
            if(!readRow(f,line))return false;
            if(!line.length()||line==headers[i])continue;
            if(!parse(line,i,seq)||seq<=tailSeq)return false;
            if(!pending){nextSource=i;nextOffset=start;}
            tailSeq=seq;pending++;
            if(pending%500==0)delay(1);
        }
        if(i==1&&!pending){nextSource=1;nextOffset=f.position();}
        f.close();
    }
    lastSeq=tailSeq;lastAck=ack;count=pending;source=nextSource;offset=nextOffset;
    for(auto &s:latestSeq)s=0;
    latestStamp="NA";
    return true;
}
static bool restore(){
    uint32_t started=millis();
    bool fast=restoreFast();
    if(!fast){
        Serial.println("[SD] CHECKPOINT FALLBACK - FULL SCAN");
        if(!restoreFull())return false;
    }
    Serial.printf("[SD] RESTORE MODE=%s | TIME=%lu ms\n",fast?"FAST":"FULL",(unsigned long)(millis()-started));
    if(fast)Serial.printf("[SD] LAST_SEQ=%lu | LAST_ACK=%lu | PENDING=%lu | OFFSET=%lu\n",lastSeq,lastAck,count,(unsigned long)offset);
    return true;
}
// Independent analog journal. The laptop owns its cursor; no changes to RS485 ACKs.
static const char aiPath[]="/analog.csv";
static const char aiHeader[]="log_id,seq,rtc,uptime_ms,ain0_mv,ain1_mv,adc0_mv,adc1_mv,power_adc_mv,rail5_mv,state";
static String aiID;
static unsigned long aiSeq=0,aiBytes=0;
static bool aiOK=false;
static bool aiFail(){
    aiOK=false;
    Serial.println("[AI SD] CHECK analog.csv - logging paused; keep original file");
    return false;
}
static bool aiRestore(){
    if(!SD.exists(aiPath)&&!append(aiPath,aiHeader))return aiFail();
    File f=SD.open(aiPath,FILE_READ);
    String line;
    if(!f||!readRow(f,line)||line!=aiHeader||f.size()>0xffffffffUL)return aiFail();
    aiBytes=f.size();
    aiSeq=0;
    if(!f.available()){
        char id[17];
        snprintf(id,sizeof(id),"%08lx%08lx",(unsigned long)esp_random(),(unsigned long)esp_random());
        aiID=id;
    }else{
        // Read only the first and final records even on a large card.
        if(!readRow(f,line)||line.length()<19||line.substring(16,19)!=",1,")return aiFail();
        aiID=line.substring(0,16);
        for(int i=0;i<16;i++)if(!isxdigit((unsigned char)aiID[i]))return aiFail();
        unsigned long start=aiBytes>256?aiBytes-256:0;
        if(!f.seek(start))return aiFail();
        if(start){while(f.available()&&f.read()!='\n'){}}
        line="";
        while(f.available())if(!readRow(f,line))return aiFail();
        if(!line.startsWith(aiID+",")||!line.endsWith(",NORMAL"))return aiFail();
        int used=0;
        if(sscanf(line.c_str()+17,"%lu,%n",&aiSeq,&used)!=1||!used||!aiSeq)return aiFail();
    }
    aiOK=true;
    return true;
}
void logAnalog(){
    static uint32_t last=0;
    uint32_t now=millis();
    if(uint32_t(now-last)<AI_LOG_PERIOD_MS||!powerReady())return;
    ADCReading a;
    uint16_t mv,level;
    if(!getADCReading(a)||!readPowerRegisters(mv,level)||level!=1)return;
    String stamp=rtcTimestamp();
    Lock l;
    if(!l.ok||!ready||!powerReady())return;
    last=now;
    if(!aiOK)return;
    char line[180];
    int len=snprintf(line,sizeof(line),"%s,%lu,%s,%lu,%lu,%lu,%lu,%lu,%u,%u,NORMAL",
        aiID.c_str(),aiSeq+1,stamp.c_str(),(unsigned long)now,
        (unsigned long)a.inputMv[0],(unsigned long)a.inputMv[1],
        (unsigned long)a.adcMv[0],(unsigned long)a.adcMv[1],unsigned(mv),unsigned(mv)*2);
    if(len<=0||size_t(len)>=sizeof(line)||aiSeq==ULONG_MAX||aiBytes>0xffffffffUL-size_t(len)-1){
        aiFail();return;
    }
    dropCursor(aiPath);
    File f=SD.open(aiPath,FILE_APPEND);
    if(!f||f.size()!=aiBytes){aiFail();return;}
    if(!powerReady()){f.close();return;}
    size_t written=f.print(String(line)+"\n");
    f.flush();f.close();
    if(written!=size_t(len)+1){aiFail();return;}
    aiBytes+=written;
    aiSeq++;
    latestStamp=stamp;
}
String analogInfo(){
    Lock l;
    if(!l.ok||!ready||!aiOK)return "~AIERR";
    return String("~AI:")+aiID+":"+String(aiSeq)+":"+String(aiBytes);
}
String analogBlock(unsigned long pos,unsigned long limit){
    Lock l;
    if(!l.ok||!ready||!aiOK||!powerReady()||pos>=limit||limit>aiBytes)return "";
    File f=SD.open(aiPath,FILE_READ);
    if(!f||f.size()!=aiBytes||!f.seek(pos))return "";
    String row,rows;
    if(!pos&&(!readRow(f,row)||row!=aiHeader))return "";
    for(unsigned i=0;i<8&&f.position()<limit&&f.available();i++){
        if(!powerReady()||!readRow(f,row)||!row.startsWith(aiID+","))return "";
        if(i)rows+='|';
        rows+=row;
    }
    if(!rows.length()||f.position()>limit)return "";
    return String("AILOG,GW001,")+String(pos)+","+String((unsigned long)f.position())+","+rows;
}

bool initSD(){
    mutex=xSemaphoreCreateMutex(); if(!mutex)return false;
    Lock l; if(!l.ok)return false;
    ready=false; pinMode(SD_CS,OUTPUT);digitalWrite(SD_CS,HIGH);
    sdSPI.begin(SD_SCK,SD_MISO,SD_MOSI,SD_CS);
    const uint32_t rates[]={GW_SD_HZ,4000000UL,400000UL};
    uint32_t hz=0,prev=0;
    for(uint32_t rate:rates){
        if(rate>GW_SD_HZ || rate==prev)continue;
        prev=rate;
        if(SD.begin(SD_CS,sdSPI,rate)){hz=rate;break;}
        SD.end();delay(100);
    }
    if(!hz)return fail("INIT FAILED");
    Serial.printf("[SD] mounted SPI request=%lu Hz\n",(unsigned long)hz);
    if(!SD.exists(paths[1])&&!append(paths[1],headers[1]))return fail("CREATE V2 LOG FAILED");
    ready=restore();
    if(ready)aiRestore();
    return ready;
}
bool saveSample(const Sample &sample){
    Lock l; if(!l.ok||!ready||!powerReady())return false;
    if(lastSeq==ULONG_MAX)return fail("SEQ EXHAUSTED");
    unsigned long seq=lastSeq+1, parsed=0;
    String row=String(sample.node)+","+String(seq)+","+String(sample.uptime)+","+
        String(sample.temperature/100.0,2)+","+String(sample.humidity/100.0,2)+","+sample.stamp;
    if(!parse(row,1,parsed)||parsed!=seq)return fail("INVALID NEW RECORD");
    if(!append(paths[1],row))return fail("WRITE FAILED");
    lastSeq=seq;count++;
    if(sample.node>=1&&sample.node<=247){
        latestMs[sample.node-1]=sample.uptime;latestRows[sample.node-1]=row;latestSeq[sample.node-1]=seq;
    }
    latestStamp=sample.stamp;
    static uint32_t lastLog=0;
    if(millis()-lastLog>=1000){
        lastLog=millis();
        Serial.printf("[SD] SAVED: %s | PENDING=%lu\n",row.c_str(),count);
    }
    return true;
}
// Snapshot a prefix of the pending log. No cursor moves until exact ACK.
bool readPendingBatch(PendingBatch &b){
    Lock l; if(!l.ok||!ready||!count||!powerReady())return false;
    b=PendingBatch{};b.baseAck=lastAck;
    uint8_t src=source; size_t pos=offset; unsigned long prev=lastAck;
    while(src<2 && b.rows<BATCH_LIMIT && b.rows<count){
        if(!SD.exists(paths[src])){if(src==0){src=1;pos=0;continue;}return fail("LOG MISSING");}
        File f=SD.open(paths[src],FILE_READ);
        if(!f||pos>f.size()||!f.seek(pos))return fail("BATCH SEEK FAILED");
        while(f.available()&&b.rows<BATCH_LIMIT&&b.rows<count){
            String row;if(!readRow(f,row))return fail("READ INCOMPLETE");
            if(!row.length()||row==headers[src])continue;
            unsigned long seq;
            if(!parse(row,src,seq))return fail("READ INVALID");
            if(seq<=lastAck)continue;
            if(seq<=prev)return fail("READ ORDER ERROR");
            if(b.rows)b.payload+='|';
            b.payload+=row;
            b.rows++;b.lastSeq=seq;b.endSource=src;b.endOffset=f.position();prev=seq;
        }
        f.close();src++;pos=0;
    }
    if(!b.rows)return fail("PENDING COUNT MISMATCH");
    return true;
}
bool saveBatchAck(const PendingBatch &b){
    Lock l;
    if(!l.ok||!ready||!powerReady()||!b.rows||b.rows>count||b.baseAck!=lastAck||
       b.lastSeq<=lastAck||b.lastSeq>lastSeq||b.endSource>1||!b.endOffset)return false;
    String entry=String(b.lastSeq)+","+String(b.endSource)+","+String((unsigned long)b.endOffset);
    if(!append(journal,entry))return fail("CHECKPOINT WRITE FAILED");
    lastAck=b.lastSeq;source=b.endSource;offset=b.endOffset;count-=b.rows;
    Serial.printf("[ACKB] OK | BATCH=%u | LAST_ACK=%lu | PENDING=%lu\n",b.rows,lastAck,count);
    return true;
}

// Read-only snapshots, sharing the writer lock. Never move the ACK cursor.
static const char* dashPaths[]={"/gateway_v2.csv","/gateway_test.csv","/ack_v2.txt","/ack_test.txt",aiPath};
String dashboardFiles(){
    Lock lock;
    String sizes;
    for(unsigned i=0;i<4;i++){
        const char *path=dashPaths[i];
        sizes+=",";
        if(!lock.ok||!ready||!powerReady()||!SD.exists(path)){sizes+="-1";continue;}
        File f=SD.open(path,FILE_READ);
        sizes+=f?String((unsigned long)f.size()):String("-1");
        if(f)f.close();
    }
    return sizes;
}
String dashboardRead(unsigned index,unsigned long pos,unsigned long limit){
    Lock lock;
    if(!lock.ok||!ready||!powerReady()||index>=5||pos>=limit)return "ERR";
    File f=SD.open(dashPaths[index],FILE_READ);
    if(!f||limit>f.size()||!f.seek(pos))return "ERR";
    uint8_t data[768];
    size_t n=limit-pos;
    if(n>sizeof(data))n=sizeof(data);
    if(f.read(data,n)!=n)return "ERR";
    f.close();
    const char* digits="0123456789abcdef";
    String out;out.reserve(2*n);
    for(size_t i=0;i<n;i++){out+=digits[data[i]>>4];out+=digits[data[i]&15];}
    return out;
}

size_t readBlock(unsigned idx,unsigned long pos,unsigned long limit,uint8_t *dst,size_t cap){
    Lock lock;
    if(!lock.ok||!ready||!powerReady()||idx>=5||pos>=limit||!cap)return 0;
    const char *path=dashPaths[idx];
    if(!streamPath||strcmp(streamPath,path)!=0||!pos||streamFile.position()!=pos||limit>streamFile.size()){
        dropCursor();
        streamFile=SD.open(path,FILE_READ);
        if(!streamFile)return 0;
        streamPath=path;
        if(limit>streamFile.size()||(pos&&!streamFile.seek(pos))){dropCursor();return 0;}
    }
    size_t n=limit-pos;
    if(n>cap)n=cap;
    bool ok=streamFile.read(dst,n)==n;
    if(!ok||n==limit-pos)dropCursor();
    return ok?n:0;
}
