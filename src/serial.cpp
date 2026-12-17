// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
#include "cross_espnow/espnow.hpp"
#include "cross_espnow/bridge_wire.h"
#include <algorithm>
#include <array>
#include <deque>
#include <stdexcept>
#include <system_error>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#else
#error "Supported host platforms: Linux and Windows"
#endif

namespace cross_espnow {
namespace {
using Clock=std::chrono::steady_clock;
using namespace std::chrono_literals;
class Port {
#ifdef _WIN32
    HANDLE fd_=INVALID_HANDLE_VALUE;
    [[noreturn]] static void fail(const char* operation) {
        throw std::system_error(static_cast<int>(GetLastError()),std::system_category(),operation);
    }
#else
    int fd_=-1;
    [[noreturn]] static void fail(const char* operation) {
        throw std::system_error(errno,std::generic_category(),operation);
    }
#endif
    void close_port() noexcept {
#ifdef _WIN32
        if (fd_!=INVALID_HANDLE_VALUE) CloseHandle(fd_);
#else
        if (fd_>=0) close(fd_);
#endif
    }
public:
    explicit Port(const std::string& path) {
#ifdef _WIN32
        const std::string name=path.rfind("\\\\.\\",0)==0 ? path : "\\\\.\\"+path;
        fd_=CreateFileA(name.c_str(),GENERIC_READ | GENERIC_WRITE,0,nullptr,
                       OPEN_EXISTING,0,nullptr);
        if (fd_==INVALID_HANDLE_VALUE) fail("CreateFile (serial)");
        try {
            DCB dcb{};
            dcb.DCBlength=sizeof(dcb);
            if (!GetCommState(fd_,&dcb)) fail("GetCommState");
            dcb.BaudRate=CBR_115200; dcb.ByteSize=8; dcb.Parity=NOPARITY; dcb.StopBits=ONESTOPBIT;
            dcb.fBinary=TRUE; dcb.fParity=FALSE; dcb.fOutxCtsFlow=FALSE; dcb.fOutxDsrFlow=FALSE;
            dcb.fDtrControl=DTR_CONTROL_DISABLE; dcb.fRtsControl=RTS_CONTROL_DISABLE;
            dcb.fDsrSensitivity=FALSE; dcb.fOutX=FALSE; dcb.fInX=FALSE;
            dcb.fErrorChar=FALSE; dcb.fNull=FALSE; dcb.fAbortOnError=FALSE;
            if (!SetCommState(fd_,&dcb)) fail("SetCommState");
            COMMTIMEOUTS timeouts{};
            timeouts.ReadIntervalTimeout=MAXDWORD;
            timeouts.WriteTotalTimeoutConstant=500;
            if (!SetCommTimeouts(fd_,&timeouts)) fail("SetCommTimeouts");
            if (!PurgeComm(fd_,PURGE_RXCLEAR|PURGE_TXCLEAR)) fail("PurgeComm");
        } catch (...) { close_port(); throw; }
#else
        fd_=open(path.c_str(),O_RDWR|O_NOCTTY|O_NONBLOCK|O_CLOEXEC);
        if (fd_<0) fail("open serial port");
        try {
            termios t{};
            if (tcgetattr(fd_,&t)<0) fail("tcgetattr");
            cfmakeraw(&t);
            if (cfsetispeed(&t,B115200)<0 || cfsetospeed(&t,B115200)<0) fail("baud rate");
            t.c_cflag &= ~(CSIZE|PARENB|CSTOPB|CRTSCTS|HUPCL);
            t.c_cflag |= CS8|CLOCAL|CREAD;
            t.c_cc[VMIN]=0; t.c_cc[VTIME]=0;
            if (tcsetattr(fd_,TCSANOW,&t)<0) fail("tcsetattr");
            if (tcflush(fd_,TCIOFLUSH)<0) fail("tcflush");
        } catch (...) { close_port(); throw; }
#endif
    }
    ~Port() { close_port(); }
    Port(const Port&)=delete;
    Port& operator=(const Port&)=delete;
    std::size_t read_some(std::uint8_t* buf,std::size_t size) {
#ifdef _WIN32
        DWORD n=0;
        if (!ReadFile(fd_,buf,static_cast<DWORD>(size),&n,nullptr)) fail("ReadFile");
        return n;
#else
        const auto n=read(fd_,buf,size);
        if (n<0) { if (errno==EAGAIN || errno==EINTR) return 0; fail("read serial"); }
        return static_cast<std::size_t>(n);
#endif
    }
    void write_all(const std::uint8_t* buf,std::size_t size) {
        const auto end=Clock::now()+2s;
        while (size) {
            if (Clock::now()>=end) throw std::runtime_error("Serial write timed out");
#ifdef _WIN32
            DWORD n=0;
            if (!WriteFile(fd_,buf,static_cast<DWORD>(size),&n,nullptr)) fail("WriteFile");
#else
            auto n=write(fd_,buf,size);
            if (n<0) {
                if (errno==EAGAIN || errno==EINTR) n=0;
                else fail("write serial");
            }
#endif
            if (n==0) { std::this_thread::sleep_for(5ms); continue; }
            buf+=n; size-=static_cast<std::size_t>(n);
        }
    }
};
class Serial final : public Radio {
    Port port_;
    Mac mac_{};
    std::size_t max_payload_=0; // negotiated in INFO
    ce_parser parser_{};
    std::uint16_t id_=0;
    std::deque<Packet> received_;
    std::deque<ce_message> replies_;
    void write_message(const ce_message& msg) {
        std::uint8_t wire[CE_MAX_WIRE+1]{};
        const auto n=ce_pack(&msg,wire+1); // leading delimiter flushes noise
        if (!n) throw std::logic_error("Serial message too large");
        port_.write_all(wire,n+1);
    }
    void pump() {
        std::array<std::uint8_t,512> buf{};
        const auto n=port_.read_some(buf.data(),buf.size());
        ce_message msg{};
        for (std::size_t i=0;i<n;++i) {
            if (!ce_feed(&parser_,buf[i],&msg)) continue;
            if (msg.type==CE_RX && msg.size>=12 && max_payload_ && msg.size<=12+max_payload_) {
                Packet p;
                std::copy_n(msg.data,6,p.source.begin());
                std::copy_n(msg.data+6,6,p.destination.begin());
                p.payload.assign(msg.data+12,msg.data+msg.size);
                if (received_.size()==64) received_.pop_front();
                received_.push_back(std::move(p));
            } else if (msg.type==CE_INFO || msg.type==CE_STATUS) {
                if (replies_.size()==16) replies_.pop_front();
                replies_.push_back(msg);
            }
        }
        if (!n) std::this_thread::sleep_for(5ms);
    }
    std::optional<ce_message> wait_reply(std::uint8_t type,std::uint16_t id,
                                         std::chrono::milliseconds timeout) {
        const auto end=Clock::now()+timeout;
        do {
            while (!replies_.empty()) {
                auto r=replies_.front(); replies_.pop_front();
                if (r.id==id && r.type==type) return r;
            }
            if (Clock::now()>=end) break;
            pump();
        } while (true);
        return {};
    }
public:
    explicit Serial(const std::string& path):port_(path) {
        // USB-UART adapters may reset the board when opened. Retry HELLO.
        for (int attempt=0;attempt<12;++attempt) {
            ce_message msg{};
            msg.type=CE_HELLO; msg.id=++id_;
            write_message(msg);
            auto response=wait_reply(CE_INFO,msg.id,500ms);
            if (!response) continue;
            if (response->size==8 && response->data[0]==CE_WIRE_VERSION_LEGACY) {
                max_payload_=max_v1;
            } else if (response->size==10 && response->data[0]==CE_WIRE_VERSION) {
                max_payload_=std::size_t(response->data[8]) |
                             (std::size_t(response->data[9])<<8);
                if (max_payload_==0 || max_payload_>max_v2)
                    throw std::runtime_error("Invalid ESP32 maximum payload");
            } else {
                throw std::runtime_error("Incompatible cross-espnow firmware");
            }
            std::copy_n(response->data+2,6,mac_.begin());
            return;
        }
        throw std::runtime_error("No ESP32 bridge response; check port, firmware and 115200 baud");
    }
    Mac local_mac() const override { return mac_; }
    std::size_t max_payload() const override { return max_payload_; }
    void send(const Mac& dest,const Bytes& payload) override {
        if (payload.empty() || payload.size()>max_payload_)
            throw std::invalid_argument("Serial payload must be 1.."+std::to_string(max_payload_)+" bytes");
        ce_message msg{};
        msg.type=CE_SEND; msg.id=++id_; msg.size=6+payload.size();
        std::copy(dest.begin(),dest.end(),msg.data);
        std::copy(payload.begin(),payload.end(),msg.data+6);
        write_message(msg);
        auto reply=wait_reply(CE_STATUS,msg.id,2s);
        if (!reply || reply->size!=1) throw std::runtime_error("ESP32 send response missing/invalid");
        if (reply->data[0]) throw std::runtime_error("ESP32 rejected send (status "+std::to_string(reply->data[0])+")");
    }
    std::optional<Packet> receive(std::chrono::milliseconds timeout) override {
        const auto end=Clock::now()+timeout;
        while (received_.empty() && Clock::now()<end) pump();
        if (received_.empty()) return {};
        auto p=std::move(received_.front()); received_.pop_front();
        return p;
    }
};
}
std::unique_ptr<Radio> open_serial(const std::string& port) { return std::make_unique<Serial>(port); }
}
