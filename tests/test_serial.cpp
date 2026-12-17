// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
// Linux-only integration test using a pseudo-terminal instead of physical hardware.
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
int main() {
    const int fd=posix_openpt(O_RDWR|O_NOCTTY|O_NONBLOCK);
    if (fd<0 || grantpt(fd)<0 || unlockpt(fd)<0) {
        std::cerr<<"Could not create pseudo-terminal\n"; return 1;
    }
    const char* name=ptsname(fd);
    if (!name) { close(fd); return 1; }
    const std::string path=name;
    const Mac mac{2,1,2,3,4,5};
    std::atomic<bool> stop=false, valid=false;
    std::thread adapter([&]{
        ce_parser parser{};
        const auto reply=[&](const ce_message& response) {
            uint8_t wire[CE_MAX_WIRE+1]{};
            const auto n=1+ce_pack(&response,wire+1);
            std::size_t offset=0;
            while (offset<n && !stop) {
                const auto w=write(fd,wire+offset,n-offset);
                if (w>0) offset+=static_cast<std::size_t>(w);
                else std::this_thread::sleep_for(2ms);
            }
        };
        while (!stop) {
            uint8_t input[128];
            auto n=read(fd,input,sizeof(input));
            if (n<=0) { std::this_thread::sleep_for(2ms); continue; }
            for (ssize_t i=0;i<n;++i) {
                ce_message msg{};
                if (!ce_feed(&parser,input[i],&msg)) continue;
                ce_message resp{};
                resp.id=msg.id;
                if (msg.type==CE_HELLO) {
                    resp.type=CE_INFO; resp.size=8;
                    resp.data[0]=CE_WIRE_VERSION; resp.data[1]=6;
                    std::copy(mac.begin(),mac.end(),resp.data+2);
                    reply(resp);
                } else if (msg.type==CE_SEND) {
                    valid=(msg.size==9 && std::equal(broadcast.begin(),broadcast.end(),msg.data)
                           && msg.data[6]==0 && msg.data[7]==42 && msg.data[8]==255);
                    // Deliver an incoming packet before the synchronous send reply.
                    ce_message rx{};
                    rx.type=CE_RX; rx.size=14;
                    std::copy(broadcast.begin(),broadcast.end(),rx.data);
                    std::copy(mac.begin(),mac.end(),rx.data+6);
                    rx.data[12]=0; rx.data[13]=99;
                    reply(rx);
                    resp.type=CE_STATUS; resp.size=1;
                    resp.data[0]=valid?0:1; reply(resp);
                }
            }
        }
    });
    int result=0;
    try {
        auto radio=open_serial(path);
        if (radio->local_mac()!=mac || radio->max_payload()!=250) throw std::runtime_error("HELLO mismatch");
        radio->send(broadcast,Bytes{0,42,255});
        auto packet=radio->receive(500ms);
        if (!valid || !packet || packet->destination!=mac || packet->payload!=Bytes({0,99}))
            throw std::runtime_error("SEND or RX mismatch");
        if (radio->receive(30ms)) throw std::runtime_error("Unexpected packet");
        std::cout<<"Serial pseudo-terminal handshake, send, receive and timeout passed.\n";
    } catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; result=1; }
    stop=true; adapter.join(); close(fd);
    return result;
}
