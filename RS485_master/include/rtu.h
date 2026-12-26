#pragma once
#include <stdint.h>
#include <stddef.h>
inline uint16_t modbusCRC(const uint8_t *b, size_t n) {
    uint16_t c=0xffff;
    while(n--) { c ^= *b++; for(int i=0;i<8;i++) c=(c&1)?(c>>1)^0xa001:c>>1; }
    return c;
}
inline void appendCRC(uint8_t *b, size_t n) {
    uint16_t c=modbusCRC(b,n); b[n]=c&255; b[n+1]=c>>8;
}
inline bool validCRC(const uint8_t *b,size_t n) {
    return n>=4 && modbusCRC(b,n-2)==(uint16_t)(b[n-2]|(b[n-1]<<8));
}
