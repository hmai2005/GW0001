#include "nodes.h"
#include "pipeline.h"
#include "main.h"
#include "rs485.h"
#include "storage.h"
#include "power.h"
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <atomic>

static QueueHandle_t samples=nullptr;
static std::atomic<QueueHandle_t> events(nullptr);
static SemaphoreHandle_t acqGate=nullptr, storeGate=nullptr;
static std::atomic<bool> running(false), maintenance(false);
static std::atomic<uint32_t> acquired(0), saved(0), failed(0);

void pipelinePowerEvent(bool warning,uint32_t mv,uint32_t uptime){
    QueueHandle_t q=events.load();
    if(!q)return;
    PowerEvent e{uptime,mv,warning};
    if(xQueueSend(q,&e,0)!=pdTRUE){
        PowerEvent discarded;
        xQueueReceive(q,&discarded,0);
        xQueueSend(q,&e,0);
    }
}
bool takePowerEvent(PowerEvent &e){QueueHandle_t q=events.load();return q&&xQueueReceive(q,&e,0)==pdTRUE;}

static void acquisition(void *){
    uint8_t cursor=0;
    for(;;){
        uint32_t start=millis();
        if(running.load()&&!maintenance.load()&&powerReady()&&
           uxQueueSpacesAvailable(samples)>0&&xSemaphoreTake(acqGate,0)==pdTRUE){
            if(!maintenance.load()&&powerReady()&&storageReady()){
                uint8_t ids[MAX_POLL];uint8_t n=pollList(ids);
                int node=ids[cursor%n];cursor=(cursor+1)%n;
                Sample s{};
                if(pollNode(node,s)){
                    // A successful transaction is queued without waiting for networking.
                    if(xQueueSend(samples,&s,0)==pdTRUE)acquired++;
                    else gatewayLog("[PIPE] SAMPLE QUEUE FULL");
                }else failed++;
            }
            xSemaphoreGive(acqGate);
        }
        uint32_t elapsed=millis()-start;
        delay(elapsed<POLL_PERIOD?POLL_PERIOD-elapsed:1);
    }
}
static void writer(void *){
    for(;;){
        if(running.load()&&powerReady()&&storageReady()&&xSemaphoreTake(storeGate,0)==pdTRUE){
            Sample s{};
            if(!maintenance.load())logAnalog();
            // Peek first. Never discard a queued sample on a low-power gate.
            if(xQueuePeek(samples,&s,0)==pdTRUE&&powerReady()){
                if(saveSample(s)){xQueueReceive(samples,&s,0);saved++;}
            }
            xSemaphoreGive(storeGate);
        }
        delay(5);
    }
}
bool initEventQueue(){events.store(xQueueCreate(8,sizeof(PowerEvent)));return events.load()!=nullptr;}
bool startPipeline(){
    samples=xQueueCreate(8,sizeof(Sample));
    acqGate=xSemaphoreCreateMutex();storeGate=xSemaphoreCreateMutex();
    if(!samples||!events.load()||!acqGate||!storeGate)return false;
    TaskHandle_t a=nullptr,b=nullptr;
    if(xTaskCreate(acquisition,"rs485",6144,nullptr,2,&a)!=pdPASS)return false;
    if(xTaskCreate(writer,"sd_writer",6144,nullptr,1,&b)!=pdPASS){vTaskDelete(a);return false;}
    running.store(true);
    return true;
}
// Called only by network/Arduino loop task before OTA. Drain queue and
// hold gates so there are no in-flight SD writes or Modbus transactions.
bool pausePipeline(){
    if(!running.load())return false;
    maintenance.store(true);
    if(xSemaphoreTake(acqGate,pdMS_TO_TICKS(1500))!=pdTRUE){maintenance.store(false);return false;}
    uint32_t start=millis();
    while(powerReady()&&storageReady()&&millis()-start<3000){
        if(xSemaphoreTake(storeGate,pdMS_TO_TICKS(50))==pdTRUE){
            if(uxQueueMessagesWaiting(samples)==0)return true;
            xSemaphoreGive(storeGate);
        }
        delay(10);
    }
    xSemaphoreGive(acqGate);maintenance.store(false);return false;
}
void resumePipeline(){
    xSemaphoreGive(storeGate);xSemaphoreGive(acqGate);
    maintenance.store(false);
}

void printPipelineStatus(){
    static uint32_t last=0, oldAcquired=0, oldSaved=0, oldFailed=0;
    uint32_t now=millis();
    if(!running.load()||now-last<5000)return;
    uint32_t a=acquired.load(), b=saved.load(), c=failed.load(), dt=now-last;
    Serial.printf("[PIPE] WINDOW=%lu ms | RX_OK=%lu | SD_OK=%lu | RTU_FAIL=%lu | RAM_QUEUE=%u\n",
        (unsigned long)dt,(unsigned long)(a-oldAcquired),(unsigned long)(b-oldSaved),
        (unsigned long)(c-oldFailed),(unsigned)uxQueueMessagesWaiting(samples));
    last=now;oldAcquired=a;oldSaved=b;oldFailed=c;
}
