# ESP-NOW USB AT Dongle — v2.0.0

A Hayes-inspired USB-to-ESP-NOW modem for the ESP32-C3 SuperMini, written
in C++ for the Arduino framework. Connect it to a Windows or Linux host
through USB CDC and use AT commands or transparent binary data mode.
This is a self-contained firmware subproject of
[Cross-ESPNOW](https://github.com/ibhelmer/cross-espnow).

**Author:** Ib Helmer Nielsen · **License:** Apache-2.0

## Features

- Bidirectional ESP-NOW unicast and broadcast, station MAC and channel selection.
- Text and binary payloads; selectable HEX or escaped TEXT receive output.
- Firmware-level ping/pong, RSSI, packet counters and connection diagnostics.
- Version 2 reliable unicast: application acknowledgments, configurable retries,
  and bounded duplicate suppression. Raw mode interoperates with other ESP-NOW devices.
- Peer discovery on the current Wi-Fi channel and a recently seen peer table.
- ESP-NOW encrypted unicast using a configurable 128-bit PMK and up to six
  per-peer 128-bit LMKs, subject to the SDK's encrypted-peer limit.
- Explicit persistent configuration in NVS flash.
- Transparent USB binary data mode with guarded Hayes-style escape sequence.
- Up to 250 radio bytes in ESP-NOW v1 compatibility mode; up to 1470 radio bytes
  if the local SDK and remote device support ESP-NOW v2.
- Non-blocking LED receive indicator (GPIO8, active LOW, configurable).
- Queued Wi-Fi callbacks with no serial output or peer operations in the callbacks.

## Repository layout

```text
espnow-at-dongle/
├── ESPNow_AT_Dongle/
│   └── ESPNow_AT_Dongle.ino
├── tests/
│   ├── mock/
│   ├── run_tests.sh
│   ├── test_dongle.cpp
│   └── test_v2.cpp
├── LICENSE
├── NOTICE
└── README.md
```

## 1. Installation

1. Install Arduino IDE 2.x and Espressif's **esp32** board package, version 3.x
   (ESP-IDF 5.x). No additional Arduino libraries are required.
2. Open `ESPNow_AT_Dongle/ESPNow_AT_Dongle.ino`.
3. Select **ESP32C3 Dev Module** or the matching ESP32-C3 SuperMini board.
4. For a board with native USB, select **USB CDC On Boot: Enabled**.
   For a board with a separate USB/UART bridge use the serial interface
   connected to that bridge instead.
5. Connect a data-capable USB cable and select the serial port, then upload.
6. In Serial Monitor, select **115200 baud** and **Both NL & CR** (or Newline).
   The command parser accepts CR, LF and CRLF.
7. Send `AT`. The response is `OK`. The startup message may be missed
   if the host opens the port after boot.

If flashing fails, hold BOOT, briefly press RESET, release BOOT, reselect the
port and upload again. For boards without the active-low GPIO8 LED, set
`DONGLE_LED_PIN` to -1, or change it to the correct active-low GPIO.

### Optional Arduino CLI build

Install Arduino CLI, then from this subproject directory:

```bash
arduino-cli config init
arduino-cli core update-index --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
arduino-cli core install esp32:esp32@3.3.5 --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
arduino-cli compile --fqbn esp32:esp32:esp32c3:CDCOnBoot=cdc ESPNow_AT_Dongle
```

The actual board menu options and port can be inspected with
`arduino-cli board details --fqbn esp32:esp32:esp32c3` and
`arduino-cli board list`. The above is a proposed hardware build procedure,
not a verified build result.

## 2. Quick start: two dongles

Use the actual station MACs displayed by each board. The following MAC
addresses, RSSI and latency are illustrative only.

| | Dongle A | Dongle B |
|---|---|---|
| USB serial port (example) | COM5 | COM6 |
| MAC (example) | 02:00:00:00:00:01 | 02:00:00:00:00:02 |
| Wi-Fi channel | 6 | 6 |

On both boards, run one command at a time:

```text
AT
AT+MAC?
AT+CHANNEL=6
AT+RXFORMAT=TEXT
```

On A, discover V2 peers on the current channel:

```text
AT+SCAN
OK
+TX:SCAN,FF:FF:FF:FF:FF:FF,BROADCAST_SENT
+SCAN:02:00:00:00:00:02,-55
+SCANDONE:1,OK
```

Then choose B and test the link:

```text
AT+DEST=02:00:00:00:00:02
AT+PING
```

Example asynchronous results from A:

```text
OK
+TX:PING,02:00:00:00:00:02,MAC_OK
+PING:PONG,02:00:00:00:00:02,12
```

B does not have to set a destination to receive data or automatically reply
to ping, reliable data or discovery. To originate data toward A, B must
select A as its destination.

Send reliable unicast from A (the default for v2):

```text
AT+SEND=Hello from A
OK
+TX:RELIABLE,02:00:00:00:00:02,MAC_OK
+ACK:OK,02:00:00:00:00:02,3,1
```

B receives an event such as:

```text
+RECV:02:00:00:00:00:01,02:00:00:00:00:02,-55,12,TEXT,"Hello from A"
```

The fields after the ACK target are the message sequence and attempts.
The example sequence depends on previous V2 transactions. Wait for the
final ACK event before issuing the next reliable send.

Broadcast to all available devices on the channel:

```text
AT+MODE=BROADCAST
AT+SEND=Hello everyone
```

Broadcast always uses raw data with no application ACK and no encryption.
Return to the previous unicast destination using `AT+MODE=UNICAST`.

For raw interoperability with v1 dongles or other ESP-NOW implementations,
use `AT+RELIABLE=0`. The legacy PING control format is retained.

## 3. AT command reference

Command names and options are case-insensitive; raw data case is preserved.
Commands are ASCII lines without an echoed command. The device accepts a
single command at a time; it returns `ERROR:BUSY` if changing configuration
or starting a new transmission during an active operation.

### General and networking

| Command | Description |
|---|---|
| `AT` | Check the serial interface |
| `AT+HELP` | Display command list |
| `AT+VERSION?` | Firmware, ESP-IDF and local ESP-NOW version |
| `AT+MAC?` | Wi-Fi station MAC |
| `AT+STATUS?` (or `AT+STATUS`) | Radio, destination, link, ping, reliability and TX status |
| `AT+STATS?` | Counters since boot |
| `AT+DEST=<MAC>` | Select unicast destination, colon-separated 6-byte MAC |
| `AT+DEST=NONE` | Clear destination |
| `AT+DEST=FF:FF:FF:FF:FF:FF` | Select broadcast, keeping the previous unicast MAC |
| `AT+DEST?` | Effective destination |
| `AT+MODE=UNICAST/BROADCAST` | Select send mode |
| `AT+MODE?` | Current send mode |
| `AT+CHANNEL=1..11` | Select Wi-Fi channel |
| `AT+CHANNEL?` | Current Wi-Fi channel |
| `AT+MTU=250/1470` | Set radio payload limit, subject to local SDK support |
| `AT+MTU?` | Current radio MTU, native maximum and current user-data maximum |
| `AT+RXFORMAT=HEX/TEXT` | Select command-mode receive representation |
| `AT+RXFORMAT?` | Current receive format |
| `AT+SCAN` | Broadcast a V2 discovery request on the current channel |
| `AT+PEERS?` | Show up to 20 recently seen peers plus configured encrypted peers |

### Data and reliability

| Command | Description |
|---|---|
| `AT+SEND=<text>` | Send exact serial bytes after '=' excluding final CR/LF |
| `AT+SENDHEX=<hex>` | Send binary bytes as pairs of hex digits, without separators |
| `AT+PING` | Unicast ping, match response and measure RTT |
| `AT+RELIABLE=0/1` | Raw or reliable unicast; default 1 |
| `AT+RELIABLE?` | Current reliability setting |
| `AT+RETRIES=0..5` | Extra attempts after the first accepted transmission; default 3 |
| `AT+RETRIES?` | Current retry limit |
| `ATO` | Enter transparent data mode; response CONNECT |
| `+++` | Leave transparent mode using the guard interval described below |

### Encryption and persistence

| Command | Description |
|---|---|
| `AT+PMK=<32 hex digits>` | Set local 128-bit Primary Master Key |
| `AT+PMK?` | PMK status SET/NONE; no key bytes printed |
| `AT+KEY=<32 hex digits>` | Set 128-bit Local Master Key for selected unicast MAC |
| `AT+KEY=NONE` | Delete the selected peer's encryption key in RAM |
| `AT+KEY?` | Selected peer key status SET/NONE |
| `AT&W` | Save active settings, including configured keys, in NVS |
| `ATZ` or `AT+RESET` | Reboot and load last saved snapshot, or defaults |
| `AT&F` | Erase this firmware's NVS namespace and reboot with factory defaults |

Initial settings: channel 6; unicast without destination; radio MTU 250;
HEX receive mode; reliable unicast on; three retries; no keys.
The scan/peer observations and counters are not saved, nor is data mode.

The firmware stores one versioned snapshot with an integrity checksum,
not a cryptographic authentication tag. Invalid snapshots are ignored
with a warning. A stored MTU unsupported by the current SDK falls back to 250.

## 4. Reliable unicast

ESP-NOW is connectionless. MAC-layer send success is not proof that the
remote application processed its data. V2 implements a compact application
frame with sender session ID and sequence number, followed by user bytes.

- A matching application ACK from the chosen MAC and matching session/sequence
  completes the transaction. An ACK means the remote firmware accepted the
  frame, **not** that the USB host consumed it or persisted it.
- After 850 ms without an ACK (and after the previous radio callback), the
  firmware retries the same message identifier, up to the configured count.
  A timeout after all attempts emits `+ACK:TIMEOUT,<mac>,<sequence>,<attempts>`.
- Successful ACK emits `+ACK:OK,<mac>,<sequence>,<attempts>`.
- Each retry emits `+RETRY:<sequence>,<attempt>`. A local retry submission
  error is logged and counts as an attempt.
- A 32-entry receive duplicate cache, with a 60-second lifetime, suppresses
  duplicate delivery and sends a fresh ACK. It does not survive reset and
  does not guarantee exactly-once delivery under arbitrary cache eviction.
- Transmissions, including control replies, are serialized. A missing TX
  callback after three seconds latches the radio in FAULT until restart.
- Raw sends and broadcasts have no application retries or ACK.

| Radio MTU | Raw user bytes | Reliable user bytes (17-byte header) |
|---:|---:|---:|
| 250 | 250 | 233 |
| 1470 | 1470 | 1453 |

The MTU option is the radio limit, not a TCP/IP MTU. Larger frames require
ESP-NOW v2 capability at both endpoints. No fragmentation/reassembly is
implemented in command mode.

## 5. Discovery and peer table

`AT+SCAN` sends a V2 discovery request using broadcast. Compatible dongles
respond with a unicast announcement after a short randomized delay.
Results are reported for approximately 1.6 seconds as `+SCAN:<mac>,<RSSI>`,
then `+SCANDONE:<count>,OK`. Discovery is one channel only, best-effort,
and may miss peers because of collisions, weak signals, local load or
incompatible encryption configuration. Repeat it if necessary.

`AT+PEERS?` shows the bounded recently seen table and configured encrypted
peers. Each result includes MAC, RSSI in dBm, age in milliseconds, and
whether this device has a key configured for that MAC. These are observations,
not proof of authorization or a persistent network connection.

## 6. Encryption

ESP-NOW uses native CCMP protection for encrypted unicast. There is no
native encrypted broadcast. Set a PMK first, then select the MAC and set
its matching LMK on **both** boards. Use unique randomly generated keys
for production; do not use example passwords.

Generate two independent random 16-byte values on a trusted host:

```bash
python3 -c "import secrets; print(secrets.token_hex(16)); print(secrets.token_hex(16))"
```

Keep these values private. Exchange the LMK over a trusted out-of-band
channel. On A and B, use the commands below (replace placeholders with
actual 32-digit hexadecimal strings):

```text
AT+PMK=<local PMK>
AT+DEST=<other board MAC>
AT+KEY=<shared peer LMK>
AT+KEY?
AT&W
AT+PING
```

The same peer LMK is required at both ends; a PMK is the local key used by
ESP-NOW to protect LMKs. Using a different LMK per peer is recommended.
This firmware retains up to six encrypted peers, subject to the SDK limit.
To change an already configured PMK, remove the encrypted peer entries
first with `AT+KEY=NONE` (select each peer), then set the new PMK and keys.

**Security limitations:** NVS is not automatically encrypted by this
firmware. Saving configuration writes the PMK and LMKs to local flash.
Use flash encryption/secure boot or avoid `AT&W` for sensitive keys.
AT commands are sent over USB in clear text and may appear in host logs.
No key values are printed by query commands. Erasing NVS does not guarantee
forensic secure erasure. Broadcast discovery and unencrypted/untrusted
frames remain observable/spoofable. MAC addresses, ping tokens and
discovery are not identity authentication; this firmware does not
independently verify per-packet cryptographic provenance beyond the
ESP-NOW driver. Do not rely on it as a complete secure transport for
sensitive data without a full security review and hardware testing.

## 7. Transparent USB data mode

Select unicast destination or broadcast mode and issue `ATO` followed by
a command line terminator. The dongle reports `CONNECT` and starts treating
USB input as **binary data**, not AT commands. CR, LF, NUL and non-ASCII bytes
are payload bytes in data mode. The CRLF terminating ATO is consumed.

The device packetizes the stream by maximum user-data size or after
approximately 20 ms of input inactivity. Received payloads are written
to the USB serial interface without RECV headers. In unicast data mode,
delivery is limited to the selected source MAC; in broadcast data mode,
data from different senders may be mixed. Use the same reliability and
encryption configuration as in command mode.

Exit data mode using the Hayes guard interval:

1. Stop **all** host serial transmission for at least 1 second.
2. Send exactly three ASCII plus bytes (`+++`), without CR or LF.
3. Do not send further bytes for at least 1 second.
4. The dongle returns `OK` and resumes command mode.

A plus sequence that does not satisfy the guard time is treated as data.
An escape discards any unsent stream buffer; an already accepted radio
transmission may finish later. While in data mode, textual TX/ACK status
is suppressed so it cannot corrupt the binary stream. After escaping,
use `AT+STATS?` to inspect retries, failures and dropped stream bytes.
USB CDC and radio queues are bounded; pace the host, especially in
reliable mode. This is not a guaranteed lossless continuous stream or a
replacement for UART hardware flow control. For loss-sensitive file/stream
transfer implement framing, integrity checks and end-to-end acknowledgments
on the hosts. App ACK only confirms remote firmware acceptance.

In a terminal that automatically adds newline, do not type the escape
using its Send button. Send the exact bytes with a serial terminal that
supports raw input, or use a host program (for example Python/pyserial):

```python
import time
import serial

with serial.Serial("COM5", 115200, timeout=1) as port:
    def at(command):
        port.write((command + "\r\n").encode("ascii"))
        # Illustrative command reader only; production hosts should parse
        # asynchronous events separately from synchronous responses.
        print(port.readline().decode(errors="replace").strip())

    at("AT+DEST=02:00:00:00:00:02")  # replace with actual MAC
    at("ATO")
    port.write(b"Hello\x00world")
    time.sleep(2)  # idle guard and time for transmission
    port.write(b"+++")
    time.sleep(1.2)
    print(port.readline().decode(errors="replace").strip())
    at("AT+STATS?")
```

## 8. Serial response protocol

Each command's synchronous final response is OK or ERROR:reason
(except ATO, which returns CONNECT). Information lines may precede the
final response. Asynchronous events can arrive independently. A production
host should read the serial port continuously and distinguish asynchronous
result types from command responses.

| Event | Meaning |
|---|---|
| `+READY:ESPNOW_AT,2.0.0` | Firmware initialized |
| `+READY:RADIO_ERROR` | Initialization failed |
| `+TX:<kind>,<mac>,MAC_OK` | Unicast radio MAC success |
| `+TX:<kind>,<mac>,BROADCAST_SENT` | Local broadcast success, no receiver ACK |
| `+TX:<kind>,<mac>,FAILED` | MAC send failure |
| `+TX:<kind>,<mac>,CALLBACK_TIMEOUT` | Radio callback missing |
| `+ACK:<result>,<mac>,<seq>,<attempts>` | Final reliable application result |
| `+RETRY:<seq>,<attempt>` | Reliable retry |
| `+PING:PONG,<mac>,<rtt_ms>` | Matching application ping reply |
| `+PING:LINK_FAIL,<mac>` / `+PING:TIMEOUT,<mac>` | Failed ping |
| `+SCAN:<mac>,<rssi>` / `+SCANDONE:<count>,<status>` | Discovery |
| `+RECV:<src>,<dst>,<rssi>,<len>,<format>,<data>` | User payload received |
| `+REPLYFAIL:...` | Automatic response failure |
| `+RADIOFAULT:...` | Reset required before next radio transmission |

HEX is two hex digits per byte. TEXT is quoted, escaping quotation marks,
backslashes and bytes outside printable ASCII as needed (non-ASCII bytes
are shown as \xHH). RX length counts raw payload bytes, not escaped
characters. Status reports recent observations with age fields; a previous
PONG does not imply a current persistent connection.

## 9. On-air wire protocol

Raw mode sends exact user payload (except reserved control signatures).
V1 legacy ping is unchanged: 13 bytes consisting of ASCII ENATPING,
type byte 1=request or 2=reply, and a 32-bit little-endian token.

V2 header:

| Offset | Bytes | Value |
|---:|---:|---|
| 0 | 8 | ASCII ENATV2!! |
| 8 | 1 | 1=DATA, 2=ACK, 3=DISCOVER, 4=ANNOUNCE |
| 9 | 4 | Session ID (random per boot), little-endian |
| 13 | 4 | Sequence number, little-endian |
| 17 | variable | User data for DATA only |

ACK echoes the DATA's session and sequence. DISCOVER is broadcast and
ANNOUNCE is unicast, echoing the discovery identifiers. DATA and ACK
are unicast. Control packets require the exact defined sizes and destination
type, and their source cannot be a multicast/broadcast address. Raw send
mode rejects valid reserved control signatures; reliability wraps arbitrary
user data inside DATA and does not interpret the inner payload.

Receive callbacks copy packet bytes, MACs, timestamp and RSSI into a FreeRTOS
queue. Peer addition/deletion, ACK processing, retransmission, discovery
and USB writes occur in the main loop, not in Wi-Fi callbacks.

## 10. Verification

The local desktop tests use mocked Arduino/ESP-IDF APIs. Run:

```bash
bash tests/run_tests.sh
```

They exercise the older and newer ESP-IDF send callback signatures,
command parser, raw data, V1 and V2 limits, unicast, broadcast, ping,
mismatched ACK rejection, retransmissions, duplicate suppression,
discovery, key registration, NVS restore/reset, binary transparent mode,
escape guard timing and radio callback timeout handling.

**Delivery verification:** desktop tests pass with g++. The actual
Arduino-ESP32 toolchain and physical boards were not available during
development. This is not a verified ESP32 binary or an RF/security test.

Perform the following on two or more boards before deployment:

| Test | Expected |
|---|---|
| AT/MAC and startup | Unique MAC and READY |
| Unicast, same channel | MAC_OK and matching application ACK and receive event |
| Raw unicast to v1 device | Byte-identical payload with RELIABLE=0 |
| Broadcast | BROADCAST_SENT and multiple receivers, no peer ACK |
| Ping, then power off remote | PONG, then LINK_FAIL or TIMEOUT |
| Discovery | Compatible V2 peers on same channel |
| Lost/mismatched ACK | Retries and final ACK TIMEOUT; no duplicate host delivery within cache limit |
| 1470-byte radio frame | V2 devices only; correct payload length |
| Correct paired LMK / wrong LMK | Correct responds; wrong key must not yield success for encrypted exchange |
| Save, power cycle, ATZ, AT&F | Saved settings restored; factory reset clears saved config |
| ATO with binary data and guarded +++ | Byte stream, then command mode |
| Long stream and slow/disconnected host | Verify pacing and inspect failure/drop counters |
| Channel mismatch | No expected discovery/ACK/ping response |

## References

- Espressif [ESP-NOW (ESP32-C3, ESP-IDF 5.5)](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32c3/api-reference/network/esp_now.html)
- Espressif [Arduino USB CDC](https://docs.espressif.com/projects/arduino-esp32/en/latest/tutorials/cdc_dfu_flash.html)
- Espressif [Arduino Preferences](https://docs.espressif.com/projects/arduino-esp32/en/latest/tutorials/preferences.html)
- [Apache License 2.0](https://www.apache.org/licenses/LICENSE-2.0)

Copyright 2026 Ib Helmer Nielsen. The source code in this subproject is
licensed under the Apache License, Version 2.0; see [LICENSE](LICENSE).
