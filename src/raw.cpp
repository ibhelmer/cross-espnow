// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
#include "cross_espnow/espnow.hpp"
#include <stdexcept>
#ifdef __linux__
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <random>
#include <system_error>
#include <unistd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <linux/if_packet.h>
#include <linux/if_ether.h>
#include <arpa/inet.h>

namespace cross_espnow {
namespace {
[[noreturn]] void fail(const char* what) {
    throw std::system_error(errno,std::generic_category(),what);
}
class Raw final : public Radio {
    int fd_=-1;
    sockaddr_ll addr_{};
    Mac mac_{};
    std::uint16_t seq_=0;
    std::random_device rng_;
public:
    explicit Raw(const std::string& name) {
        if (name.empty() || name.size()>=IFNAMSIZ)
            throw std::invalid_argument("Invalid interface name");
        const auto index=if_nametoindex(name.c_str());
        if (!index) fail("if_nametoindex");
        fd_=socket(AF_PACKET,SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK,htons(ETH_P_ALL));
        if (fd_<0) fail("socket (CAP_NET_RAW required)");
        try {
            ifreq req{};
            std::memcpy(req.ifr_name,name.c_str(),name.size()+1);
            if (ioctl(fd_,SIOCGIFHWADDR,&req)<0) fail("SIOCGIFHWADDR");
            if (req.ifr_hwaddr.sa_family!=ARPHRD_IEEE80211_RADIOTAP)
                throw std::runtime_error("Expected radiotap monitor interface, not Ethernet/managed Wi-Fi");
            std::memcpy(mac_.data(),req.ifr_hwaddr.sa_data,6);
            addr_.sll_family=AF_PACKET;
            addr_.sll_protocol=htons(ETH_P_ALL);
            addr_.sll_ifindex=static_cast<int>(index);
            if (bind(fd_,reinterpret_cast<sockaddr*>(&addr_),sizeof(addr_))<0) fail("bind");
        } catch (...) { close(fd_); throw; }
    }
    ~Raw() override { close(fd_); }
    Mac local_mac() const override { return mac_; }
    std::size_t max_payload() const override { return max_v2; }
    void send(const Mac& dest,const Bytes& payload) override {
        if (payload.empty()) throw std::invalid_argument("Empty payload");
        std::array<std::uint8_t,4> random{};
        for (auto& b : random) b=static_cast<std::uint8_t>(rng_());
        auto frame=encode(mac_,dest,payload,payload.size()<=max_v1?1:2,seq_++,random);
        // radiotap RATE field (2 x 500 kbps = 1 Mbps); 2.4 GHz only.
        Bytes packet{0,0,9,0,4,0,0,0,2};
        packet.insert(packet.end(),frame.begin(),frame.end());
        auto target=addr_;
        target.sll_halen=6;
        std::copy(dest.begin(),dest.end(),target.sll_addr);
        const auto sent=sendto(fd_,packet.data(),packet.size(),0,
            reinterpret_cast<sockaddr*>(&target),sizeof(target));
        if (sent<0) fail("sendto");
        if (static_cast<std::size_t>(sent)!=packet.size()) throw std::runtime_error("Short packet send");
    }
    std::optional<Packet> receive(std::chrono::milliseconds timeout) override {
        using Clock=std::chrono::steady_clock;
        const auto end=Clock::now()+timeout;
        std::array<std::uint8_t,8192> buf{};
        while (Clock::now()<end) {
            const auto left=std::chrono::duration_cast<std::chrono::milliseconds>(end-Clock::now()).count();
            pollfd p{fd_,POLLIN,0};
            const auto r=poll(&p,1,static_cast<int>(std::clamp<long long>(left,1,1000)));
            if (r<0) { if (errno==EINTR) continue; fail("poll"); }
            if (!r) continue;
            if (p.revents&(POLLERR|POLLHUP|POLLNVAL)) throw std::runtime_error("Monitor interface unavailable");
            sockaddr_ll from{};
            socklen_t len=sizeof(from);
            const auto n=recvfrom(fd_,buf.data(),buf.size(),0,reinterpret_cast<sockaddr*>(&from),&len);
            if (n<0) { if (errno==EINTR || errno==EAGAIN) continue; fail("recvfrom"); }
            if (from.sll_pkttype==PACKET_OUTGOING) continue;
            auto packet=decode_radiotap(buf.data(),static_cast<std::size_t>(n));
            if (packet && packet->source!=mac_ &&
                (packet->destination==mac_ || packet->destination==broadcast)) return packet;
        }
        return {};
    }
};
}
std::unique_ptr<Radio> open_raw(const std::string& name) { return std::make_unique<Raw>(name); }
}
#else
namespace cross_espnow {
std::unique_ptr<Radio> open_raw(const std::string&) {
    throw std::runtime_error("Native raw Wi-Fi transmit is Linux-only; use ESP32 serial transport");
}
}
#endif
