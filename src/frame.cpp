// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
#include "cross_espnow/espnow.hpp"
#include <algorithm>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace cross_espnow {
namespace {
constexpr std::array<std::uint8_t,3> oui{0x18,0xfe,0x34};
unsigned le16(const std::uint8_t* p) { return p[0] | (unsigned(p[1]) << 8); }
unsigned le32(const std::uint8_t* p) {
    return le16(p) | (le16(p+2) << 16);
}
bool equal_oui(const std::uint8_t* p) {
    return std::equal(oui.begin(), oui.end(), p);
}
int hex(char c) {
    if (c >= '0' && c <= '9') return c-'0';
    if (c >= 'a' && c <= 'f') return c-'a'+10;
    if (c >= 'A' && c <= 'F') return c-'A'+10;
    return -1;
}
}
Mac parse_mac(const std::string& text) {
    Mac mac{};
    if (text.size() != 17) throw std::invalid_argument("Expected MAC aa:bb:cc:dd:ee:ff");
    for (std::size_t i=0; i<6; ++i) {
        const auto j=i*3;
        const int hi=hex(text[j]), lo=hex(text[j+1]);
        if (hi<0 || lo<0 || (i<5 && text[j+2]!=':'))
            throw std::invalid_argument("Invalid MAC address");
        mac[i]=static_cast<std::uint8_t>(hi*16+lo);
    }
    return mac;
}
std::string format_mac(const Mac& mac) {
    std::ostringstream s;
    s << std::hex << std::setfill('0');
    for (std::size_t i=0; i<6; ++i) {
        if (i) s << ':';
        s << std::setw(2) << unsigned(mac[i]);
    }
    return s.str();
}
Bytes encode(const Mac& source, const Mac& dest, const Bytes& payload,
             unsigned version, std::uint16_t sequence,
             const std::array<std::uint8_t,4>& random) {
    if ((version != 1 && version != 2) ||
        payload.size() > (version == 1 ? max_v1 : max_v2))
        throw std::invalid_argument("Unsupported ESP-NOW version or payload length");
    Bytes out(24,0);
    out.reserve(32+payload.size()+42);
    out[0]=0xd0; // management/action, protocol version 0
    std::copy(dest.begin(), dest.end(), out.begin()+4);
    std::copy(source.begin(), source.end(), out.begin()+10);
    std::copy(broadcast.begin(), broadcast.end(), out.begin()+16);
    const unsigned sc=(sequence & 0x0fffU)<<4;
    out[22]=static_cast<std::uint8_t>(sc);
    out[23]=static_cast<std::uint8_t>(sc>>8);
    out.push_back(127);
    out.insert(out.end(),oui.begin(),oui.end());
    out.insert(out.end(),random.begin(),random.end());
    std::size_t offset=0;
    do {
        const auto n=std::min(max_v1,payload.size()-offset);
        const bool more=offset+n<payload.size();
        out.push_back(221);
        out.push_back(static_cast<std::uint8_t>(5+n));
        out.insert(out.end(),oui.begin(),oui.end());
        out.push_back(4);
        out.push_back(static_cast<std::uint8_t>(version | (more ? 0x10 : 0)));
        out.insert(out.end(),payload.begin()+offset,payload.begin()+offset+n);
        offset+=n;
    } while (offset<payload.size());
    return out;
}
std::optional<Packet> decode(const std::uint8_t* d, std::size_t size) {
    if (!d || size<39 || size>32+6*7+max_v2) return {};
    // Reject protected, fragmented, DS and ordered frames; retry/power bits okay.
    if (d[0]!=0xd0 || (d[1]&0xc7)!=0 || (d[22]&0x0f)!=0 ||
        !std::equal(broadcast.begin(),broadcast.end(),d+16) ||
        d[24]!=127 || !equal_oui(d+25)) return {};
    Packet p;
    std::copy_n(d+4,6,p.destination.begin());
    std::copy_n(d+10,6,p.source.begin());
    std::size_t offset=32, count=0;
    bool more=false;
    do {
        if (++count>6 || size-offset<7 || d[offset]!=221) return {};
        const auto len=std::size_t(d[offset+1]);
        if (len<5 || len>size-offset-2 ||
            !equal_oui(d+offset+2) || d[offset+5]!=4) return {};
        const auto flags=d[offset+6];
        const unsigned version=flags&0xf;
        if (version!=1 && version!=2) return {};
        if (p.version && p.version!=version) return {};
        if ((version==1 && (flags&0xf0)) || (version==2 && (flags&0xe0))) return {};
        p.version=version;
        more=(flags&0x10)!=0;
        const auto n=len-5;
        if (p.payload.size()+n>(version==1 ? max_v1 : max_v2)) return {};
        p.payload.insert(p.payload.end(),d+offset+7,d+offset+7+n);
        offset+=len+2;
        if (!more && offset!=size) return {};
    } while (more);
    return p;
}
std::optional<Packet> decode_radiotap(const std::uint8_t* d, std::size_t n) {
    if (!d || n<8 || d[0]!=0) return {};
    const std::size_t h=le16(d+2);
    if (h<8 || h>n) return {};
    const auto first=le32(d+4);
    auto present=first;
    std::size_t offset=8;
    // All presence words precede the fields.
    while (present&0x80000000U) {
        if (h-offset<4) return {};
        present=le32(d+offset);
        offset+=4;
    }
    if (first&1U) { // TSFT: aligned 8-byte field
        offset=(offset+7U)&~std::size_t(7);
        if (offset>h || h-offset<8) return {};
        offset+=8;
    }
    if (first&2U) {
        if (offset>=h) return {};
        const auto flags=d[offset];
        if (flags&0x40) return {}; // bad FCS
        if (flags&0x10) {
            if (n-h<4) return {};
            n-=4;
        }
    }
    return decode(d+h,n-h);
}
}
