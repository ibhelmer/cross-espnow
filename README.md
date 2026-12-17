# cross-espnow

An independent C++17 implementation of the unencrypted ESP-NOW wire protocol
for Linux and Windows, with an ESP32 USB/UART radio backend written in C.

**Author:** Ib Helmer Nielsen  
**Copyright:** © 2026 Ib Helmer Nielsen  
**License:** Apache License 2.0 ([LICENSE](LICENSE), [NOTICE](NOTICE))  
**Version:** 0.1.0 — experimental / hardware validation pending.

ESP-NOW carries application bytes inside IEEE 802.11 vendor-specific Action
frames instead of TCP/IP. Devices can exchange messages on the same Wi-Fi
channel without associating with an access point.

## Platform support

| Feature | Linux native Wi-Fi | Linux ESP32 USB | Windows ESP32 USB |
|---|---|---|---|
| Host language | C++17 | C++17 | C++17 |
| Interface | AF_PACKET + radiotap | POSIX serial | Win32 serial |
| Send / receive | Implemented; depends on driver | Implemented | Implemented |
| ESP-NOW payload | v1: 1–250 bytes; v2: 251–1470 bytes | 1–250 bytes | 1–250 bytes |
| Channel selection | `iw` | ESP32 firmware config | ESP32 firmware config |
| Radio needed | Injection-capable Wi-Fi adapter | ESP32 DevKit | ESP32 DevKit |

Native transmission on Windows is deliberately **not** claimed: Winsock
raw sockets operate at the IP layer, not at raw 802.11 management-frame
level. Npcap can capture such frames with supporting drivers, but its
raw Wi-Fi injection feature remains an open issue. The ESP32 transport
avoids this limitation and provides the *same* host API and CLI on both
platforms. It uses Espressif's ESP-IDF radio implementation, not emulated
ESP-NOW over TCP/UDP.

The native Linux backend implements the actual ESP-NOW frame format
independently. The serial backend delegates radio processing to firmware.

> Initial release: compiled and software-tested on Linux. Windows builds
> are configured in CI; physical Wi-Fi/ESP32 testing and firmware flashing
> must still be performed. Windows and firmware builds are not locally verified.

## Architecture

```text
                  cross_espnow::Radio (C++ API)
                       /                 \
            Linux raw backend           Serial backend
               AF_PACKET                 Linux | Windows
                  |                          |
          radiotap + 802.11              COBS + CRC16
                  |                          |
           injection-capable             USB-UART
           Wi-Fi adapter                  ESP32 (ESP-IDF)
                  |                          |
                  +------- ESP-NOW RF -------+
                        same 2.4 GHz channel
```

Source layout:

- `include/cross_espnow/espnow.hpp` — public C++ API and frame codec.
- `src/frame.cpp` — frame encoding/decoding, radiotap and MAC handling.
- `src/raw.cpp` — native Linux monitor-mode packet socket.
- `src/serial.cpp` — Linux and Windows serial transport.
- `include/cross_espnow/bridge_wire.h` — shared C/C++ USB framing.
- `firmware/esp32/` — ESP-IDF radio bridge in C.
- `examples/espnow_cli.cpp` — CLI for interactive experiments.
- `tests/` — protocol and serial integration tests.

## 1. Compile and install on Linux

Ubuntu/Debian:

```bash
sudo apt update
sudo apt install build-essential cmake git iw iproute2
git clone https://github.com/ibhelmer/cross-espnow.git
cd cross-espnow
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
sudo cmake --install build
espnow-cli --help
```

The default prefix is usually `/usr/local`. To install without root, use
`cmake --install build --prefix "$HOME/.local"`, then add
`$HOME/.local/bin` to PATH. No libpcap dependency is needed.

A minimal GNU Make alternative (builds without CMake):

```bash
make -j
make test
./build-make/espnow-cli --help
```

## 2. Native Linux wireless setup

Use a **dedicated** Wi-Fi adapter that supports monitor mode and frame
injection via mac80211. Monitor mode support alone is not proof of
transmit support. Use a permitted 2.4 GHz channel; this example uses 6.

```bash
iw dev
iw list
# Replace phy0 with the correct physical radio from iw dev.
sudo iw phy phy0 interface add mon0 type monitor
sudo ip link set mon0 up
sudo iw dev mon0 set channel 6
iw dev mon0 info
sudo espnow-cli raw mon0 info
```

An existing associated interface on the same PHY may prevent channel
changes. Use a spare adapter, or disconnect the associated interface
before configuring monitor mode. Do not disconnect a remote management
interface. Transmit/receive require CAP_NET_RAW (or root); configure the
interface with administrative permissions. Inspect the displayed MAC.

On computer B:

```bash
sudo espnow-cli raw mon0 receive
```

On computer A (first test with broadcast):

```bash
sudo espnow-cli raw mon0 send ff:ff:ff:ff:ff:ff "Hello from Linux"
```

For unicast, replace the destination with B's displayed radio MAC. Some
monitor interfaces do not provide normal hardware acknowledgements for
unicast; test broadcast first. The backend requests a 1 Mbps radiotap
rate for compatibility, but the driver ultimately controls transmission.

For binary data:

```bash
sudo espnow-cli raw mon0 send-hex ff:ff:ff:ff:ff:ff 000102ff
```

After testing, remove the monitor interface:

```bash
sudo ip link set mon0 down
sudo iw dev mon0 del
```

The raw backend is limited to interfaces presenting radiotap headers,
not Ethernet or Wi-Fi managed-mode interfaces.

## 3. Compile and install on Windows 10/11

Install Git, CMake 3.16+, and Visual Studio 2022 (or Build Tools) with
**Desktop development with C++** and a current Windows SDK. In an
x64 Developer PowerShell:

```powershell
git clone https://github.com/ibhelmer/cross-espnow.git
cd cross-espnow
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix "$env:LOCALAPPDATA\cross-espnow"
& "$env:LOCALAPPDATA\cross-espnow\bin\espnow-cli.exe" --help
```

To run without installing, use `.\build\Release\espnow-cli.exe`.
No Winsock or Npcap SDK is required for the serial backend. Windows
communicates with an ESP32 over a standard COM port; install the
CP210x/CH340 USB-UART driver if the board is not recognized. Do not use
the same COM port simultaneously in a serial monitor.

## 4. Flash the ESP32 USB radio bridge (both platforms)

Use a classic ESP32 DevKit with ESP32-WROOM and an onboard USB-to-UART0
bridge (e.g. CP210x or CH340). This firmware targets **ESP-IDF v5.4.x**,
whose send callback signature it uses; other IDF versions are not
validated. The board does not need to be associated with an AP.

Install ESP-IDF 5.4.x using Espressif's installation guide:
https://docs.espressif.com/projects/esp-idf/en/v5.4/esp32/get-started/

In an ESP-IDF terminal, from the repository root:

```bash
cd firmware/esp32
idf.py set-target esp32
idf.py menuconfig
# Cross ESP-NOW bridge -> 2.4 GHz Wi-Fi channel (default: 6)
idf.py build
# Linux: substitute the actual USB serial port
idf.py -p /dev/ttyUSB0 flash
# Windows: substitute the actual COM port
# idf.py -p COM5 flash
```

Repeat for a second board if both computers are using the USB transport.
The firmware uses UART0, 115200 baud, 8N1 with no flow control and
disables ordinary ESP-IDF UART logging to keep the serial stream binary.
Reset the board after flashing if needed. Do not leave `idf.py monitor`
running. Boot ROM output, if present, is ignored by the bounded parser.

Linux: if access fails, check `ls -l /dev/ttyUSB*` and add your account
to the serial-port group (usually `dialout`), then log out and back in:

```bash
sudo usermod -aG dialout "$USER"
```

## 5. Windows ↔ Linux demonstration

Set every participating radio to channel 6 (or another identical legal
channel). Start the receiver first.

Windows, with a flashed board on COM5:

```powershell
.\build\Release\espnow-cli.exe serial COM5 info
.\build\Release\espnow-cli.exe serial COM5 receive
```

Linux with a flashed ESP32:

```bash
espnow-cli serial /dev/ttyUSB0 info
espnow-cli serial /dev/ttyUSB0 send ff:ff:ff:ff:ff:ff "Hello Windows"
```

Alternatively Linux with native monitor-mode Wi-Fi:

```bash
sudo espnow-cli raw mon0 send ff:ff:ff:ff:ff:ff "Hello Windows"
```

Reverse the direction: stop the receiver on Windows with Ctrl+C, start
a Linux receiver (`espnow-cli serial /dev/ttyUSB0 receive` or
`sudo espnow-cli raw mon0 receive`), and send from Windows:

```powershell
.\build\Release\espnow-cli.exe serial COM5 send ff:ff:ff:ff:ff:ff "Hello Linux"
```

For unicast, use the actual destination radio MAC printed by `info`.
Serial mode uses the ESP32 station MAC, not the PC's MAC. USB firmware
limits payloads to 250 bytes for v1 compatibility. Native Linux can also
encode v2 frames up to 1470 bytes for v2-capable peers.

## 6. Use the C++ library in your application

```cpp
#include <cross_espnow/espnow.hpp>
#include <chrono>
#include <iostream>

int main() {
    using namespace cross_espnow;
    // On Windows: open_serial("COM5");
    // On Linux: open_raw("mon0") or open_serial("/dev/ttyUSB0");
    auto radio = open_serial("/dev/ttyUSB0");
    std::cout << format_mac(radio->local_mac()) << '\n';
    radio->send(broadcast, Bytes{'H', 'i'});
    if (auto packet = radio->receive(std::chrono::seconds(3))) {
        std::cout << format_mac(packet->source)
                  << ": " << packet->payload.size() << " bytes\n";
    }
}
```

In a separate project, after installation:

```cmake
cmake_minimum_required(VERSION 3.16)
project(my_app LANGUAGES CXX)
find_package(cross_espnow CONFIG REQUIRED)
add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE cross_espnow::cross_espnow)
```

If you installed into a nonstandard prefix, configure your project with
`-DCMAKE_PREFIX_PATH=<install-prefix>`. The API is synchronous; one
thread should own a Radio instance. Use an application-level queue for
multi-threaded access. `send()` reports backend acceptance, not delivery.
`receive()` returns an optional Packet or reports an I/O failure via an
exception. No underlying IP stack is required.

## 7. Wire format and interoperability

The native encoder builds the Action frame using a 24-byte 802.11 MAC
header, vendor category 127, Espressif OUI `18:FE:34`, four random bytes,
and vendor elements (ID 221, type 4). Address 1 is the destination,
address 2 is the source, address 3 is broadcast. On Linux, radiotap
metadata precedes the MAC header and is not transmitted over the air.
The received FCS, when flagged by radiotap, is stripped; the TX driver
generates the FCS.

Version 1 uses one vendor element containing at most 250 payload bytes.
Version 2 uses up to six elements of at most 250 bytes each and uses a
continuation bit until the final element. Frame decoding checks the
lengths, OUI, version, type, continuation and supported header flags.
The native backend only accepts broadcast or local-destination frames.

The **USB bridge protocol is private to this project**, not the ESP-NOW
radio format. Each record is COBS encoded and zero delimited; internally
it contains a one-byte message type, 16-bit little-endian request ID,
payload, and CRC-16/CCITT-FALSE (poly 0x1021, initial 0xffff, CRC stored
little-endian). The serial parser is bounded and recovers at delimiters.

| Type | Direction | Body |
|---|---|---|
| 0x01 HELLO | host → radio | empty |
| 0x81 INFO | radio → host | wire version (1), channel, station MAC (6 B) |
| 0x02 SEND | host → radio | destination MAC (6 B), data (1–250 B) |
| 0x82 STATUS | radio → host | one byte: 0 submitted, 1 bad size, 2 ESP-IDF error, 3 busy |
| 0x83 RX | radio → host | source MAC (6 B), destination MAC (6 B), data (0–250 B) |

Responses echo the request ID. RX messages are asynchronous, ID 0.
Host receive queue holds up to 64 packets and drops oldest on overflow;
firmware holds 16 and drops incoming packets on overflow. A serial send
waits at most two seconds for acceptance. Firmware adds unencrypted
peers as needed, up to the ESP-IDF peer limit; reboot clears the peer
table. No automatic retries or over-air acknowledgements are exposed.

## 8. Security, limitations and validation

- This initial implementation sends **unencrypted** ESP-NOW frames.
  CCMP, LMK/PMK management, authenticated pairing, replay protection,
  duplicate suppression and application-level acknowledgements are not
  implemented. CRC detects accidental USB link errors; it is not
  cryptographic authentication.
- Do not use this version for secrets, safety-critical control or
  production systems. Test only with equipment and spectrum you are
  authorized to use.
- Windows TX requires the USB bridge. Native Linux operation depends
  on the actual Wi-Fi driver and regulatory/channel configuration.
- No IP routing, virtual NIC, automatic channel negotiation or secure
  peer discovery. Serial transport is capped at 250 radio bytes.
- Software tests include a known frame vector, v1/v2 boundaries,
  malformed/truncated frames, radiotap/FCS, CRC/COBS round trips and
  randomized malformed inputs. Linux also runs a pseudo-terminal
  integration test for serial handshake, sending, reception and timeout.
- CI builds host code on Ubuntu and Windows. A successful host build
  does not demonstrate RF interoperability. The firmware and both
  radio backends need validation on real hardware.

Suggested hardware acceptance test:

1. Flash two classic ESP32 boards on the same channel.
2. Run `info` to verify distinct station MAC addresses.
3. Send a broadcast and unicast in each direction across Windows/Linux,
   first via USB on both sides, then with Linux native Wi-Fi.
4. Verify binary payloads, 250-byte payloads, wrong-channel behavior
   and (native v2 peers only) 1470-byte messages. Use a third monitor
   interface with Wireshark to inspect the on-air frames.
5. Check packet loss and delivery at the application layer before use.

## References

- [Espressif ESP-NOW programming guide](https://docs.espressif.com/projects/esp-idf/en/v5.4/esp32/api-reference/network/esp_now.html)
- [Linux mac80211 frame injection](https://www.kernel.org/doc/html/latest/networking/mac80211-injection.html)
- [Linux packet sockets](https://man7.org/linux/man-pages/man7/packet.7.html)
- [Microsoft TCP/IP raw sockets](https://learn.microsoft.com/en-us/windows/win32/winsock/tcp-ip-raw-sockets-2)
- [Npcap raw Wi-Fi injection limitation](https://github.com/nmap/npcap/issues/85)
- [Apache License 2.0](https://www.apache.org/licenses/LICENSE-2.0)

This project is independent and is not affiliated with Espressif.
Third-party software and hardware remain subject to their own licenses.
