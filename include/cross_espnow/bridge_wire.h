// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
#ifndef CROSS_ESPNOW_BRIDGE_WIRE_H
#define CROSS_ESPNOW_BRIDGE_WIRE_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// USB wire format: COBS([type, id low, id high, data..., CRC16 little-endian]) + 0.
// CRC-16/CCITT-FALSE, initial 0xffff. Zero delimiters also resynchronize after noise.
// USB version 2 extends the INFO body and increases the payload limit.
#define CE_WIRE_VERSION_LEGACY 1u
#define CE_WIRE_VERSION 2u
#define CE_RADIO_MAX_V1 250u
#define CE_RADIO_MAX_V2 1470u
#define CE_MAX_DATA (12u+CE_RADIO_MAX_V2)
#define CE_MAX_RAW (CE_MAX_DATA+5u)
#define CE_MAX_WIRE (CE_MAX_RAW+CE_MAX_RAW/254u+3u)
enum { CE_HELLO=1, CE_SEND=2, CE_INFO=0x81, CE_STATUS=0x82, CE_RX=0x83 };
typedef struct {
    uint8_t type;
    uint16_t id;
    size_t size;
    uint8_t data[CE_MAX_DATA];
} ce_message;
typedef struct {
    size_t size;
    int overflow;
    uint8_t data[CE_MAX_WIRE];
} ce_parser;
static inline uint16_t ce_crc(const uint8_t* data,size_t n) {
    uint16_t crc=0xffff;
    for (size_t i=0;i<n;++i) {
        crc=(uint16_t)(crc^((uint16_t)data[i]<<8));
        for (unsigned j=0;j<8;++j)
            crc=(uint16_t)((crc&0x8000u)?(((uint32_t)crc<<1)^0x1021u):((uint32_t)crc<<1));
    }
    return crc;
}
static inline size_t ce_pack(const ce_message* msg,uint8_t out[CE_MAX_WIRE]) {
    uint8_t raw[CE_MAX_RAW];
    if (msg->size>CE_MAX_DATA) return 0;
    raw[0]=msg->type; raw[1]=(uint8_t)msg->id; raw[2]=(uint8_t)(msg->id>>8);
    memcpy(raw+3,msg->data,msg->size);
    const size_t n=msg->size+3;
    const uint16_t crc=ce_crc(raw,n);
    raw[n]=(uint8_t)crc; raw[n+1]=(uint8_t)(crc>>8);
    size_t write=1, code_index=0;
    uint8_t code=1;
    for (size_t i=0;i<n+2;++i) {
        if (raw[i]==0) {
            out[code_index]=code; code_index=write++; code=1;
        } else {
            out[write++]=raw[i];
            if (++code==255) { out[code_index]=code; code_index=write++; code=1; }
        }
    }
    out[code_index]=code; out[write++]=0;
    return write;
}
// Feed one octet; returns 1 for a complete validated message, 0 otherwise.
static inline int ce_feed(ce_parser* p,uint8_t b,ce_message* msg) {
    if (b) {
        if (!p->overflow && p->size<sizeof(p->data)) p->data[p->size++]=b;
        else p->overflow=1;
        return 0;
    }
    const size_t n=p->size;
    const int overflow=p->overflow;
    p->size=0; p->overflow=0;
    if (overflow || !n) return 0;
    uint8_t raw[CE_MAX_RAW];
    size_t r=0,w=0;
    while (r<n) {
        const unsigned code=p->data[r++];
        if (!code || code-1>n-r || code-1>sizeof(raw)-w) return 0;
        for (unsigned i=1;i<code;++i) raw[w++]=p->data[r++];
        if (code!=255 && r<n) {
            if (w==sizeof(raw)) return 0;
            raw[w++]=0;
        }
    }
    if (w<5 || ce_crc(raw,w-2)!=(uint16_t)(raw[w-2]|((uint16_t)raw[w-1]<<8))) return 0;
    msg->type=raw[0]; msg->id=(uint16_t)(raw[1]|((uint16_t)raw[2]<<8));
    msg->size=w-5;
    memcpy(msg->data,raw+3,msg->size);
    return 1;
}
#endif
