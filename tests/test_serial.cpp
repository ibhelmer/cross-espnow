// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
// Linux-only integration tests using a pseudo-terminal instead of physical hardware.
#include "cross_espnow/espnow.hpp"
#include "cross_espnow/bridge_wire.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

using namespace cross_espnow;
using namespace std::chrono_literals;
namespace {
Bytes pattern(std::size_t n) {
    Bytes out(n);
    for (std::size_t i=0;i<n;++i) out[i]=static_cast<std::uint8_t>(i*31);
    return out;
}
int run_case(unsigned wire_version,std::size_t limit) {
    const int fd=posix_openpt(O_RDWR|O_NOCTTY|O_NONBLOCK);
    if (fd<0 || grantpt(fd)<0 || unlockpt(fd)<0) {
        if (fd>=0) close(fd);
        std::cerr<<"Could not create pseudo-terminal\n"; return 1;
    }
    const char* name=ptsname(fd);
    if (!name) { close(fd); return 1; }
    const std::string path=name;
    const Mac mac{2,1,2,3,4,5};
    std::atomic<bool> stop=false, valid=true;
    std::atomic<unsigned> send_count=0;
    std::thread adapter([&]{
        ce_parser parser{};
        const auto reply=[&](const ce_message& response) {
            uint8_t wire[CE_MAX_WIRE+1]{};
            const auto n=1+ce_pack(&response,wire+1);
            std::size_t offset=0;
            while (offset<n && !stop) {
                // Intentionally split messages across many reads.
                const auto w=write(fd,wire+offset,std::min<std::size_t>(79,n-offset));
                if (w>0) offset+=static_cast<std::size_t>(w);
                else std::this_thread::sleep_for(2ms);
            }
        };
        while (!stop) {
            uint8_t input[128];
            auto n=read(fd,input,sizeof(input));
            if (n<=0) { std::this_thread::sleep_for(2ms); continue; }
            ce_message msg{};
            for (ssize_t i=0;i<n;++i) {
                if (!ce_feed(&parser,input[i],&msg)) continue;
                ce_message resp{};
                resp.id=msg.id;
                if (msg.type==CE_HELLO) {
                    resp.type=CE_INFO;
                    resp.size=wire_version==CE_WIRE_VERSION_LEGACY?8:10;
                    resp.data[0]=static_cast<std::uint8_t>(wire_version);
                    resp.data[1]=6;
                    std::copy(mac.begin(),mac.end(),resp.data+2);
                    if (resp.size==10) {
                        resp.data[8]=static_cast<std::uint8_t>(limit);
                        resp.data[9]=static_cast<std::uint8_t>(limit>>8);
                    }
                    reply(resp);
                } else if (msg.type==CE_SEND) {
                    ++send_count;
                    bool good=msg.size>6 && msg.size<=6+limit &&
                        std::equal(broadcast.begin(),broadcast.end(),msg.data);
                    if (good) {
                        auto expected=pattern(msg.size-6);
                        good=std::equal(expected.begin(),expected.end(),msg.data+6);
                    }
                    if (!good) valid=false;
                    // Deliver incoming packet before synchronous status to verify buffering.
                    if (good) {
                        ce_message rx{};
                        rx.type=CE_RX; rx.size=12+msg.size-6;
                        std::copy(broadcast.begin(),broadcast.end(),rx.data);
                        std::copy(mac.begin(),mac.end(),rx.data+6);
                        std::copy_n(msg.data+6,msg.size-6,rx.data+12);
                        reply(rx);
                    }
                    resp.type=CE_STATUS; resp.size=1;
                    resp.data[0]=good?0:1; reply(resp);
                }
            }
        }
    });
    int result=0;
    try {
        auto radio=open_serial(path);
        if (radio->local_mac()!=mac || radio->max_payload()!=limit)
            throw std::runtime_error("HELLO mismatch");
        std::vector<std::size_t> lengths{1,249,250};
        if (limit>250) lengths.insert(lengths.end(),{251,500,1250,1470});
        for (auto length:lengths) {
            const auto data=pattern(length);
            radio->send(broadcast,data);
            auto packet=radio->receive(500ms);
            if (!valid || !packet || packet->source!=broadcast ||
                packet->destination!=mac || packet->payload!=data || packet->version!=0)
                throw std::runtime_error("SEND or RX mismatch at "+std::to_string(length)+" bytes");
        }
        try {
            radio->send(broadcast,Bytes(limit+1));
            throw std::runtime_error("Oversized payload accepted");
        } catch (const std::invalid_argument&) {}
        try {
            radio->send(broadcast,{});
            throw std::runtime_error("Empty payload accepted");
        } catch (const std::invalid_argument&) {}
        if (send_count!=lengths.size()) throw std::runtime_error("Unexpected SEND count");
        if (radio->receive(30ms)) throw std::runtime_error("Unexpected packet");
        std::cout<<"Serial bridge v"<<wire_version<<": handshake, send/receive up to "
                 <<limit<<" bytes, bounds and timeout passed.\n";
    } catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; result=1; }
    stop=true; adapter.join(); close(fd);
    return result;
}
}
int main() {
    int result=run_case(CE_WIRE_VERSION_LEGACY,max_v1);
    result|=run_case(CE_WIRE_VERSION,max_v2);
    return result;
}
