#pragma once
#include <Arduino.h>
#include "pipeline.h"
#define SD_CS 12
#define SD_MOSI 13
#define SD_MISO 10
#define SD_SCK 11
#define BATCH_LIMIT 8
struct PendingBatch {
    String payload;
    unsigned long baseAck=0, lastSeq=0;
    uint8_t rows=0, endSource=0;
    size_t endOffset=0;
};
struct StorageStatus {
    bool ready;
    unsigned long seq, ack, pending;
};
bool initSD();
bool storageReady();
unsigned long storageLastSeq();
unsigned long storageLastAck();
unsigned long storagePending();
StorageStatus storageStatus();
bool saveSample(const Sample &sample);
bool readPendingBatch(PendingBatch &batch);
bool saveBatchAck(const PendingBatch &batch);
bool storageLatest(int node, String &row, unsigned long &seq);
String storageTimestamp();

String dashboardFiles();
String dashboardRead(unsigned index, unsigned long offsetBytes, unsigned long limit);

void logAnalog();
String analogInfo();
String analogBlock(unsigned long pos,unsigned long limit);
size_t readBlock(unsigned idx,unsigned long pos,unsigned long limit,uint8_t *dst,size_t cap);

void endFileRead();
