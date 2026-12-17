// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
#include "cross_espnow/espnow.hpp"
#include "cross_espnow/bridge_wire.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <random>
#include <stdexcept>
using namespace cross_espnow;
#define CHECK(x) do { if (!(x)) { std::cerr<<"FAIL line "<<__LINE__<<": " #x "\n"; std::exit(1); } } while (0)
int main() {
    const auto src=parse_mac("02:01:02:03:04:05");
    CHECK(format_mac(src)=="02:01:02:03:04:05");
    try { (void)parse_mac("02:01:02:03:04:0z"); CHECK(false); } catch(const std::invalid_argument&) {}
    // Fixed wire vector (IEEE 802.11 Action, broadcast, OUI, random, v1, 'hi').
    const Bytes golden={0xd0,0x00,0x00,0x00,255,255,255,255,255,255,
        2,1,2,3,4,5,255,255,255,255,255,255,0x30,0x12,
        127,0x18,0xfe,0x34,1,2,3,4,221,7,0x18,0xfe,0x34,4,1,'h','i'};
    CHECK(encode(src,broadcast,{'h','i'},1,0x123,{1,2,3,4})==golden);
    auto p=decode(golden);
    CHECK(p && p->source==src && p->destination==broadcast && p->version==1 && p->payload==Bytes({'h','i'}));
    for (std::size_t n=0;n<golden.size();++n) CHECK(!decode(golden.data(),n));
    for (const auto size : {0u,1u,249u,250u,251u,500u,1250u,1470u}) {
        Bytes data(size);
        for (std::size_t i=0;i<data.size();++i) data[i]=static_cast<std::uint8_t>(i);
        const unsigned version=size<=250?1:2;
        auto frame=encode(src,broadcast,data,version,0,{0,0,0,0});
        auto packet=decode(frame);
        CHECK(packet && packet->payload==data && packet->version==version);
        if (size>250) {
            CHECK(frame[38]==0x12);
            frame[38]=2; CHECK(!decode(frame)); // missing continuation flag
        }
    }
    // Check an explicit v2 frame with a small payload and a six-element
    // golden layout for a maximum-length v2 datagram.
    const auto v2short=encode(src,broadcast,{'h','i'},2,0x123,{1,2,3,4});
    auto v2golden=golden; v2golden[38]=2;
    CHECK(v2short==v2golden && decode(v2short)->version==2);
    const auto full=encode(src,broadcast,Bytes(max_v2,0xa5),2,0,{0,0,0,0});
    CHECK(full.size()==32+1470+6*7);
    for (unsigned i=0;i<6;++i) {
        const auto off=32+257*i;
        CHECK(full[off]==221 && full[off+1]==(i<5?255:225));
        CHECK(full[off+6]==(i<5?0x12:2));
    }
    for (std::size_t n=0;n<full.size();++n) CHECK(!decode(full.data(),n));
    auto bad=full; bad[32+5*257+6]=0x12; CHECK(!decode(bad));
    auto mixed=full; mixed[32+5*257+6]=1; CHECK(!decode(mixed));
    try { (void)encode(src,broadcast,Bytes(251),1,0,{}); CHECK(false); } catch(const std::invalid_argument&) {}
    try { (void)encode(src,broadcast,Bytes(1471),2,0,{}); CHECK(false); } catch(const std::invalid_argument&) {}
    for (auto index : {0,16,24,25,32,33,34,37,38}) {
        auto wrong=golden; wrong[index]^=0xff; CHECK(!decode(wrong));
    }
    auto protected_frame=golden; protected_frame[1]=0x40; CHECK(!decode(protected_frame));
    Bytes radiotap={0,0,9,0,2,0,0,0,0x10};
    radiotap.insert(radiotap.end(),golden.begin(),golden.end());
    radiotap.insert(radiotap.end(),4,0); // capture driver reports FCS present
    CHECK(decode_radiotap(radiotap.data(),radiotap.size()));
    radiotap[8]=0x50; CHECK(!decode_radiotap(radiotap.data(),radiotap.size()));
    const std::uint8_t crc_vector[]={'1','2','3','4','5','6','7','8','9'};
    CHECK(ce_crc(crc_vector,sizeof(crc_vector))==0x29b1);
    std::mt19937 rng(42);
    ce_parser parser{};
    for (std::size_t n=0;n<=CE_MAX_DATA;++n) {
        ce_message a{},b{};
        a.type=CE_RX; a.id=65535; a.size=n;
        for (std::size_t i=0;i<n;++i) a.data[i]=static_cast<uint8_t>(rng());
        uint8_t wire[CE_MAX_WIRE];
        auto len=ce_pack(&a,wire); CHECK(len>0 && len<=CE_MAX_WIRE && wire[len-1]==0);
        unsigned got=0;
        for (std::size_t i=0;i<len;++i) got+=ce_feed(&parser,wire[i],&b);
        CHECK(got==1 && a.type==b.type && a.id==b.id && a.size==b.size);
        CHECK(std::equal(a.data,a.data+n,b.data));
        wire[1]^=0x40; got=0;
        for (std::size_t i=0;i<len;++i) got+=ce_feed(&parser,wire[i],&b);
        CHECK(got==0);
    }
    // Worst-case COBS runs and zero-filled maximum-size messages.
    for (uint8_t fill : {uint8_t(0),uint8_t(0xff)}) {
        ce_message a{},b{};
        a.type=CE_RX; a.id=65535; a.size=CE_MAX_DATA;
        std::fill_n(a.data,a.size,fill);
        uint8_t wire[CE_MAX_WIRE]; const auto len=ce_pack(&a,wire);
        CHECK(len>0 && len<=CE_MAX_WIRE);
        unsigned got=0;
        for (std::size_t i=0;i<len;++i) got+=ce_feed(&parser,wire[i],&b);
        CHECK(got==1 && b.size==CE_MAX_DATA && std::equal(a.data,a.data+a.size,b.data));
        a.size=CE_MAX_DATA+1; CHECK(!ce_pack(&a,wire));
    }
    ce_message msg{};
    for (std::size_t i=0;i<CE_MAX_WIRE+40;++i) CHECK(!ce_feed(&parser,1,&msg));
    CHECK(!ce_feed(&parser,0,&msg));
    msg.type=CE_HELLO; msg.id=1; msg.size=0;
    uint8_t wire[CE_MAX_WIRE]; auto len=ce_pack(&msg,wire);
    unsigned found=0;
    for(std::size_t i=0;i<len;++i) found+=ce_feed(&parser,wire[i],&msg);
    CHECK(found==1);
    for (int i=0;i<20000;++i) {
        Bytes garbage(rng()%1600);
        for (auto& b:garbage) b=static_cast<uint8_t>(rng());
        (void)decode(garbage);
        (void)decode_radiotap(garbage.data(),garbage.size());
        for (auto b:garbage) (void)ce_feed(&parser,b,&msg);
        (void)ce_feed(&parser,0,&msg);
    }
    std::cout << "Codec, radiotap, CRC, COBS and malformed-input tests passed.\n";
}
