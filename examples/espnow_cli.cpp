// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
#include "cross_espnow/espnow.hpp"
#include <chrono>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace cross_espnow;
using namespace std::chrono_literals;
namespace {
int digit(char c) {
    if (c>='0'&&c<='9') return c-'0';
    if (c>='a'&&c<='f') return c-'a'+10;
    if (c>='A'&&c<='F') return c-'A'+10;
    throw std::invalid_argument("Invalid hexadecimal payload");
}
Bytes hex_payload(const std::string& s) {
    if (s.size()%2) throw std::invalid_argument("Hex payload needs an even number of digits");
    Bytes out;
    for (std::size_t i=0;i<s.size();i+=2)
        out.push_back(static_cast<std::uint8_t>(digit(s[i])*16+digit(s[i+1])));
    return out;
}
void print(const Packet& p) {
    std::cout << format_mac(p.source) << " -> " << format_mac(p.destination)
              << " [" << p.payload.size() << " bytes] ";
    if (p.version) std::cout << "v" << p.version << ' ';
    std::cout << "hex=" << std::hex << std::setfill('0');
    for (auto b:p.payload) std::cout << std::setw(2) << unsigned(b);
    std::cout << std::dec << " text=\"";
    for (auto b:p.payload) std::cout << (b>=32&&b<=126?static_cast<char>(b):'.');
    std::cout << "\"\n" << std::flush;
}
void usage() {
    std::cerr << "Usage:\n"
              << "  espnow-cli raw|serial DEVICE info\n"
              << "  espnow-cli raw|serial DEVICE receive\n"
              << "  espnow-cli raw|serial DEVICE send DEST_MAC TEXT\n"
              << "  espnow-cli raw|serial DEVICE send-hex DEST_MAC HEX\n"
              << "  raw: Linux monitor interface (e.g. mon0)\n"
              << "  serial: ESP32 bridge (/dev/ttyUSB0 or COM5)\n";
}
}
int main(int argc,char** argv) {
    try {
        if (argc==2 && std::string(argv[1])=="--help") { usage(); return 0; }
        if (argc<4) { usage(); return 2; }
        const std::string backend=argv[1], command=argv[3];
        if (((command=="info" || command=="receive") && argc!=4) ||
            ((command=="send" || command=="send-hex") && argc!=6) ||
            (command!="info" && command!="receive" && command!="send" && command!="send-hex")) {
            usage(); return 2;
        }
        std::unique_ptr<Radio> radio;
        if (backend=="raw") radio=open_raw(argv[2]);
        else if (backend=="serial") radio=open_serial(argv[2]);
        else { usage(); return 2; }
        std::cout << "Local radio MAC: " << format_mac(radio->local_mac())
                  << ", maximum payload: " << radio->max_payload() << " bytes\n" << std::flush;
        if (command=="info") return 0;
        if (command=="send" || command=="send-hex") {
            const auto destination=parse_mac(argv[4]);
            const std::string text=argv[5];
            const Bytes payload=command=="send-hex"?hex_payload(text):Bytes(text.begin(),text.end());
            radio->send(destination,payload);
            std::cout << "Submitted " << payload.size() << " bytes (delivery not confirmed).\n";
            return 0;
        }
        std::cout << "Waiting for ESP-NOW packets (Ctrl+C to stop)...\n" << std::flush;
        for (;;) if (auto packet=radio->receive(500ms)) print(*packet);
    } catch (const std::exception& e) {
        std::cerr << "cross-espnow: " << e.what() << '\n';
        return 1;
    }
}
