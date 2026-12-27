/*
 * ESPNow_AT_Dongle v2.0.0
 * Copyright 2026 Ib Helmer Nielsen
 * SPDX-License-Identifier: Apache-2.0
 * ESP32-C3 SuperMini / Arduino-ESP32 3.x (ESP-IDF 5.x)
 * USB CDC serial command interface for ESP-NOW.
 * See README.md for the AT protocol and hardware test plan.
 */
#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <cstddef>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_system.h>
#include <esp_random.h>
#include <esp_err.h>
#include <esp_idf_version.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <atomic>
#include <cstring>
#include <strings.h>

#if ESP_IDF_VERSION_MAJOR < 5
#error "Install Arduino-ESP32 3.x (ESP-IDF 5.x)."
#endif

#ifndef DONGLE_LED_PIN
#define DONGLE_LED_PIN 8  // SuperMini blue LED, active LOW; -1 = disabled
#endif

class Dongle {
 public:
  static constexpr uint16_t LEGACY_MTU = 250;
#ifdef ESP_NOW_MAX_DATA_LEN_V2
  static constexpr uint16_t MAX_PAYLOAD = ESP_NOW_MAX_DATA_LEN_V2;
#else
  static constexpr uint16_t MAX_PAYLOAD = LEGACY_MTU;
#endif
  static constexpr size_t LINE_CAP = 2 * MAX_PAYLOAD + 40;
  static constexpr uint32_t TX_TIMEOUT_MS = 3000;
  static constexpr uint32_t PING_TIMEOUT_MS = 3000;
  static constexpr uint8_t DEFAULT_CHANNEL = 6;
  static constexpr uint8_t MAX_KEYS = 6;
  static constexpr uint8_t MAX_KNOWN = 20;
  static constexpr uint8_t MAX_DEDUP = 32;
  static constexpr uint32_t ACK_TIMEOUT_MS = 850;
  static constexpr uint32_t SCAN_WINDOW_MS = 1600;
  static constexpr uint32_t GUARD_MS = 1000;
  static constexpr uint32_t DATA_IDLE_MS = 20;
  static constexpr size_t V2_HEADER = 17;

  void begin() {
    instance = this;
    Serial.begin(115200);
    if (DONGLE_LED_PIN >= 0) {
      pinMode(DONGLE_LED_PIN, OUTPUT);
      digitalWrite(DONGLE_LED_PIN, HIGH);
    }

    rxQueue = xQueueCreate(8, sizeof(RxEvent));
    txQueue = xQueueCreate(1, sizeof(esp_now_send_status_t));
    if (!rxQueue || !txQueue) {
      initError = "QUEUE_ALLOCATION";
      return bootNotice();
    }
    if (!WiFi.mode(WIFI_STA)) {
      initError = "WIFI_STA";
      return bootNotice();
    }
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false, false);
    WiFi.setSleep(false);
    if (!checkInit(esp_wifi_get_mac(WIFI_IF_STA, ownMac))) return bootNotice();
    loadConfig();
    if (!checkInit(esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE))) return bootNotice();
    if (!checkInit(esp_now_init())) return bootNotice();
    if (!checkInit(esp_now_get_version(&nowVersion))) return bootNotice();
    nativeMtu = nowVersion >= 2 ? MAX_PAYLOAD : LEGACY_MTU;
    if (mtu > nativeMtu) { mtu=LEGACY_MTU; Serial.println("+WARN:MTU_FALLBACK"); }
    session=esp_random();
    if (havePmk && !checkInit(esp_now_set_pmk(pmk))) return bootNotice();
    for (auto& k:keys) {
      if (k.used && !checkInit(installEncrypted(k.mac,k.lmk))) return bootNotice();
    }
    if (!checkInit(esp_now_register_recv_cb(receiveCallback))) return bootNotice();
    // The compiler infers Info from esp_now_send_cb_t: uint8_t on older IDF 5.x,
    // esp_now_send_info_t on IDF 5.5+. Only one radio send is ever in flight.
    if (!checkInit(esp_now_register_send_cb(sendCallback))) return bootNotice();
    if (!checkInit(addPeer(broadcastMac))) return bootNotice();
    ready = true;
    initError = "NONE";
    bootNotice();
  }

  void tick() {
    processSend();
    processReceive();
    checkTimeouts();
    serviceReplies();
    serviceReliable();
    serviceScan();
    serviceEscape();
    serviceTransparent();
    if (ledOn && millis() - ledStart >= 70) {
      if (DONGLE_LED_PIN >= 0) digitalWrite(DONGLE_LED_PIN, HIGH);
      ledOn = false;
    }
    // A long USB line must not starve radio callbacks.
    for (unsigned i = 0; i < 512 && Serial.available(); ++i) {
      // Apply backpressure by leaving unread bytes in the USB driver when
      // our one pending stream block is full. The host must still pace
      // traffic: device/host USB buffering is finite.
      if (transparent && !plusCount && streamLen>=userLimit()) {
        serviceTransparent(true);
        if (streamLen>=userLimit()) break;
      }
      int c = Serial.read();
      if (c < 0) break;
      if (transparent) transparentChar(static_cast<uint8_t>(c));
      else readChar(static_cast<char>(c));
    }
    serviceEscape();
    serviceTransparent();
    delay(1);
  }

 private:
  enum class Kind : uint8_t { NONE, DATA, PING, RELIABLE, SCAN, REPLY };
  enum class Result : uint8_t { NONE, PENDING, MAC_OK, BROADCAST_SENT, FAILED, TIMEOUT };
  enum class PingResult : uint8_t { NONE, WAITING, PONG, LINK_FAIL, TIMEOUT };

  struct RxEvent {
    uint8_t src[6], dst[6];
    int8_t rssi;
    uint16_t len;
    uint32_t receivedAt;
    uint8_t data[MAX_PAYLOAD];
  };
  struct Reply {
    uint8_t mac[6];
    uint8_t type; // 0 = legacy PING reply, otherwise V2 control type
    uint32_t session, sequence, queued;
    uint16_t wait;
  };
  struct Key {
    uint8_t used;
    uint8_t mac[6];
    uint8_t lmk[16];
  };
  struct Known {
    bool used, seen;
    uint8_t mac[6];
    int8_t rssi;
    uint32_t seenAt, scanId;
  };
  struct Duplicate {
    bool used;
    uint8_t mac[6];
    uint32_t session, sequence, seenAt;
  };
  // Only byte arrays and fixed-width integer fields; version and checksum
  // reject unrelated/corrupted snapshots rather than silently using them.
  struct __attribute__((packed)) Snapshot {
    uint32_t magic;
    uint16_t schema;
    uint16_t mtu;
    uint8_t channel, haveDest, broadcast, textRx, reliable, retries, havePmk;
    uint8_t dest[6], pmk[16];
    Key keys[MAX_KEYS];
    uint32_t checksum;
  };
  struct ActiveTx {
    Kind kind = Kind::NONE;
    uint8_t mac[6] = {};
    uint32_t started = 0;
  };

  static Dongle* instance;
  const uint8_t broadcastMac[6] = {255,255,255,255,255,255};
  const uint8_t controlMagic[8] = {'E','N','A','T','P','I','N','G'};
  static constexpr size_t CONTROL_LEN = 13;
  static constexpr uint8_t PING_REQ = 1, PING_ACK = 2;
  const uint8_t v2Magic[8] = {'E','N','A','T','V','2','!','!'};
  enum V2Type : uint8_t { V2_DATA=1, V2_ACK=2, V2_SCAN=3, V2_ANNOUNCE=4 };
  Key keys[MAX_KEYS] = {};
  Known known[MAX_KNOWN] = {};
  Duplicate duplicate[MAX_DEDUP] = {};
  bool havePmk=false, reliable=true;
  uint8_t pmk[16]={}, retries=3;
  uint32_t session=0, nextSequence=0;
  bool reliablePending=false;
  bool scanPending=false;
  uint32_t scanStarted=0, scanSequence=0;
  uint16_t scanCount=0;
  uint32_t appSequence=0, appAttemptAt=0;
  uint8_t appMac[6]={}, appAttempts=0;
  uint16_t appLen=0;
  uint8_t appPacket[MAX_PAYLOAD]={};
  const char* lastAck="NONE";
  uint32_t appAcked=0, appFailed=0, appRetried=0, duplicateCount=0;
  bool transparent=false, skipLf=false;
  uint8_t plusCount=0;
  uint32_t lastInputAt=0;
  size_t streamLen=0;
  uint8_t streamBuffer[MAX_PAYLOAD]={};
  uint32_t streamDropped=0;

  QueueHandle_t rxQueue = nullptr, txQueue = nullptr;
  std::atomic<uint32_t> rxDropped{0}, callbackDropped{0};
  uint32_t txOk = 0, txFailed = 0, txRejected = 0, rxCount = 0, replyDropped = 0;
  uint32_t nowVersion = 0;
  uint16_t mtu = LEGACY_MTU, nativeMtu = LEGACY_MTU;
  uint8_t ownMac[6] = {}, dest[6] = {};
  uint8_t channel = DEFAULT_CHANNEL;
  bool ready = false, fault = false, haveDest = false, broadcast = false, textRx = false;
  const char* initError = "NOT_INITIALIZED";
  ActiveTx tx;
  Result lastTx = Result::NONE;
  Kind lastTxKind = Kind::NONE;
  uint8_t lastTxMac[6] = {};
  PingResult lastPing = PingResult::NONE;
  bool pingPending = false;
  uint8_t pingMac[6] = {};
  uint32_t pingToken = 0, pingStarted = 0, pingRtt = 0, pingFinished = 0;
  bool peerSeen = false;
  uint32_t peerLastRx = 0;
  int8_t peerRssi = 0;

  Reply replies[8] = {};
  uint8_t replyHead = 0, replyCount = 0;
  bool ledOn = false;
  uint32_t ledStart = 0;
  char line[LINE_CAP] = {};
  size_t lineLen = 0;
  bool badLine = false;
  uint8_t sendBuffer[MAX_PAYLOAD] = {};
  char output[4 * MAX_PAYLOAD + 3] = {};

  static bool equalMac(const uint8_t* a, const uint8_t* b) { return memcmp(a,b,6) == 0; }
  bool isBroadcast(const uint8_t* mac) const { return equalMac(mac, broadcastMac); }
  bool validUnicast(const uint8_t* mac) const {
    static const uint8_t zero[6] = {};
    return !(mac[0] & 1) && !equalMac(mac, zero) && !equalMac(mac, ownMac);
  }
  static void printMac(const uint8_t* mac) {
    Serial.printf("%02X:%02X:%02X:%02X:%02X:%02X",
                  mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
  }
  static int nibble(char c) {
    if (c >= '0' && c <= '9') return c-'0';
    if (c >= 'a' && c <= 'f') return c-'a'+10;
    if (c >= 'A' && c <= 'F') return c-'A'+10;
    return -1;
  }
  static bool parseMac(const char* s, uint8_t* mac) {
    if (strlen(s) != 17) return false;
    for (unsigned i=0; i<6; ++i) {
      int a=nibble(s[i*3]), b=nibble(s[i*3+1]);
      if (a<0 || b<0 || (i<5 && s[i*3+2]!=':')) return false;
      mac[i]=(a<<4)|b;
    }
    return true;
  }
  static bool parseNumber(const char* s, unsigned max, unsigned& result) {
    if (!*s) return false;
    unsigned n=0;
    for (; *s; ++s) {
      if (*s<'0' || *s>'9') return false;
      unsigned d=*s-'0';
      if (n>max/10 || (n==max/10 && d>max%10)) return false;
      n=n*10+d;
    }
    result=n;
    return true;
  }
  static bool eq(const char* a, const char* b) { return strcasecmp(a,b)==0; }
  static bool prefix(const char* s, const char* p) { return strncasecmp(s,p,strlen(p))==0; }
  static void ok() { Serial.println("OK"); }
  static void error(const char* reason) { Serial.print("ERROR:"); Serial.println(reason); }
  bool checkInit(esp_err_t err) {
    if (err == ESP_OK) return true;
    initError = esp_err_to_name(err);
    return false;
  }
  void bootNotice() {
    Serial.println(ready ? "+READY:ESPNOW_AT,2.0.0" : "+READY:RADIO_ERROR");
    if (ready) { Serial.print("+MAC:"); printMac(ownMac); Serial.println(); }
    else error(initError);
  }
  bool radioAvailable() {
    if (!ready) { error(initError); return false; }
    if (fault) { error("RADIO_FAULT_USE_AT+RESET"); return false; }
    return true;
  }
  bool configAvailable() {
    if (!radioAvailable()) return false;
    if (tx.kind != Kind::NONE || pingPending || reliablePending || scanPending) { error("BUSY"); return false; }
    return true;
  }
  const uint8_t* target() const { return broadcast ? broadcastMac : (haveDest ? dest : nullptr); }

  // Radio callbacks execute on the Wi-Fi task: copy data into fixed-size queues,
  // never print, allocate, add peers or call esp_now_send from those callbacks.
  static void receiveCallback(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
    Dongle* d=instance;
    if (!d || !d->rxQueue) return;
    if (!info || !info->src_addr || !info->des_addr || !data || len<=0 || len>MAX_PAYLOAD) {
      ++d->rxDropped;
      return;
    }
    RxEvent e = {};
    memcpy(e.src, info->src_addr, 6);
    memcpy(e.dst, info->des_addr, 6);
    e.rssi=info->rx_ctrl ? info->rx_ctrl->rssi : 0;
    e.len=static_cast<uint16_t>(len);
    e.receivedAt=millis();
    memcpy(e.data, data, len);
    if (xQueueSend(d->rxQueue, &e, 0) != pdTRUE) ++d->rxDropped;
  }
  template<typename Info>
  static void sendCallback(const Info*, esp_now_send_status_t status) {
    Dongle* d=instance;
    if (d && d->txQueue && xQueueSend(d->txQueue, &status, 0) != pdTRUE) ++d->callbackDropped;
  }

  esp_err_t addPeer(const uint8_t* mac) {
    if (esp_now_is_peer_exist(mac)) return ESP_OK;
    esp_now_peer_info_t peer = {};
    memcpy(peer.peer_addr, mac, 6);
    peer.ifidx = WIFI_IF_STA;
    peer.channel = 0; // use radio's current channel
    int key=keyIndex(mac);
    if (key>=0) {
      peer.encrypt = true;
      memcpy(peer.lmk,keys[key].lmk,16);
    }
    return esp_now_add_peer(&peer);
  }
  void cleanupPeer(const uint8_t* mac) {
    if (!isBroadcast(mac) && keyIndex(mac)<0) {
      esp_err_t e=esp_now_del_peer(mac);
      if (e!=ESP_OK && e!=ESP_ERR_ESPNOW_NOT_FOUND) {
        fault=true;
        if (!transparent) Serial.printf("+RADIOFAULT:PEER_DELETE,%s\n",esp_err_to_name(e));
      }
    }
  }
  const char* startTx(Kind kind, const uint8_t* mac, const uint8_t* data, size_t len) {
    if (fault || !ready || tx.kind != Kind::NONE) return "BUSY_OR_RADIO_FAULT";
    esp_err_t e=addPeer(mac);
    if (e!=ESP_OK) { ++txRejected; return esp_err_to_name(e); }
    tx.kind=kind;
    memcpy(tx.mac,mac,6);
    tx.started=millis();
    e=esp_now_send(mac,data,len);
    if (e!=ESP_OK) {
      tx.kind=Kind::NONE;
      cleanupPeer(mac);
      ++txRejected;
      return esp_err_to_name(e);
    }
    if (kind!=Kind::REPLY) {
      lastTx=Result::PENDING;
      lastTxKind=kind;
      memcpy(lastTxMac,mac,6);
    }
    return nullptr;
  }
  static const char* kindName(Kind k) {
    switch(k) {
      case Kind::DATA: return "DATA";
      case Kind::PING: return "PING";
      case Kind::RELIABLE: return "RELIABLE";
      case Kind::SCAN: return "SCAN";
      case Kind::REPLY: return "REPLY";
      default: return "NONE";
    }
  }
  static const char* resultName(Result r) {
    switch(r) {
      case Result::PENDING: return "PENDING";
      case Result::MAC_OK: return "MAC_OK";
      case Result::BROADCAST_SENT: return "BROADCAST_SENT";
      case Result::FAILED: return "FAILED";
      case Result::TIMEOUT: return "CALLBACK_TIMEOUT";
      default: return "NONE";
    }
  }
  static const char* pingName(PingResult r) {
    switch(r) {
      case PingResult::WAITING: return "WAITING";
      case PingResult::PONG: return "PONG";
      case PingResult::LINK_FAIL: return "LINK_FAIL";
      case PingResult::TIMEOUT: return "TIMEOUT";
      default: return "NONE";
    }
  }
  void finishPing(PingResult result, uint32_t rtt=0) {
    if (!pingPending) return;
    pingPending=false;
    lastPing=result;
    pingRtt=rtt;
    pingFinished=millis();
    Serial.print("+PING:"); Serial.print(pingName(result)); Serial.print(",");
    printMac(pingMac);
    if (result==PingResult::PONG) Serial.printf(",%lu",(unsigned long)rtt);
    Serial.println();
  }
  void processSend() {
    if (!txQueue) return;
    esp_now_send_status_t status;
    if (xQueueReceive(txQueue, &status, 0)!=pdTRUE) return;
    if (tx.kind==Kind::NONE || fault) return;
    const Kind kind=tx.kind;
    bool success=status==ESP_NOW_SEND_SUCCESS;
    Result result=success ? (isBroadcast(tx.mac)?Result::BROADCAST_SENT:Result::MAC_OK) : Result::FAILED;
    if (success) ++txOk; else ++txFailed;
    if (kind!=Kind::REPLY) {
      lastTx=result;
      if (!transparent) {
        Serial.print("+TX:"); Serial.print(kindName(kind)); Serial.print(",");
        printMac(tx.mac); Serial.print(","); Serial.println(resultName(result));
      }
    } else if (!success && !transparent) {
      Serial.print("+REPLYFAIL:"); printMac(tx.mac); Serial.println();
    }
    cleanupPeer(tx.mac);
    tx.kind=Kind::NONE;
    if (kind==Kind::PING && !success) finishPing(PingResult::LINK_FAIL);
  }
  void checkTimeouts() {
    uint32_t now=millis();
    if (tx.kind!=Kind::NONE && now-tx.started>=TX_TIMEOUT_MS) {
      ++txFailed;
      if (tx.kind!=Kind::REPLY) {
        lastTx=Result::TIMEOUT;
        if (!transparent) {
          Serial.print("+TX:"); Serial.print(kindName(tx.kind)); Serial.print(",");
          printMac(tx.mac); Serial.println(",CALLBACK_TIMEOUT");
        }
      }
      // Never reuse a send slot after a missing callback: a late callback
      // could otherwise be mistaken for completion of a different packet.
      tx.kind=Kind::NONE;
      fault=true;
      if (!transparent) Serial.println("+RADIOFAULT:CALLBACK_TIMEOUT,USE_AT+RESET");
      if (pingPending) finishPing(PingResult::TIMEOUT);
    }
    if (pingPending && now-pingStarted>=PING_TIMEOUT_MS) finishPing(PingResult::TIMEOUT);
    if (callbackDropped.load()!=0 && !fault) {
      fault=true;
      if (!transparent) Serial.println("+RADIOFAULT:CALLBACK_QUEUE_OVERFLOW,USE_AT+RESET");
    }
  }

  bool isControl(const uint8_t* data, size_t len) const {
    return len==CONTROL_LEN && memcmp(data,controlMagic,8)==0 &&
           (data[8]==PING_REQ || data[8]==PING_ACK);
  }
  void controlPacket(uint8_t* data, uint8_t type, uint32_t token) const {
    memcpy(data,controlMagic,8);
    data[8]=type;
    for (unsigned i=0; i<4; ++i) data[9+i]=(token>>(i*8))&0xff;
  }
  static uint32_t getToken(const uint8_t* data) {
    uint32_t n=0;
    for (unsigned i=0; i<4; ++i) n|=static_cast<uint32_t>(data[9+i])<<(i*8);
    return n;
  }
  void queueReply(const uint8_t* mac, uint8_t type, uint32_t id, uint32_t seq=0, uint16_t wait=0) {
    if (replyCount==8) { ++replyDropped; return; }
    Reply& r=replies[(replyHead+replyCount)%8];
    memcpy(r.mac,mac,6);
    r.type=type; r.session=id; r.sequence=seq;
    r.queued=millis(); r.wait=wait;
    ++replyCount;
  }
  void serviceReplies() {
    if (!replyCount || tx.kind!=Kind::NONE || fault || !ready) return;
    Reply r=replies[replyHead];
    if (millis()-r.queued<r.wait) return;
    replyHead=(replyHead+1)%8;
    --replyCount;
    uint8_t packet[V2_HEADER];
    size_t len;
    if (!r.type) { controlPacket(packet,PING_ACK,r.session); len=CONTROL_LEN; }
    else { makeV2(packet,r.type,r.session,r.sequence); len=V2_HEADER; }
    if (const char* e=startTx(Kind::REPLY,r.mac,packet,len)) {
      ++replyDropped;
      if (!transparent) Serial.printf("+REPLYFAIL:%s\n",e);
    }
  }

  void blink() {
    if (DONGLE_LED_PIN<0) return;
    digitalWrite(DONGLE_LED_PIN,LOW);
    ledStart=millis();
    ledOn=true;
  }
  void printPayload(const uint8_t* data, size_t len) {
    static const char hex[]="0123456789ABCDEF";
    size_t pos=0;
    if (textRx) output[pos++]='"';
    for (size_t i=0; i<len; ++i) {
      uint8_t c=data[i];
      if (!textRx) {
        output[pos++]=hex[c>>4]; output[pos++]=hex[c&15];
      } else if (c=='"' || c=='\\') {
        output[pos++]='\\'; output[pos++]=c;
      } else if (c>=32 && c<=126) output[pos++]=c;
      else {
        output[pos++]='\\'; output[pos++]='x';
        output[pos++]=hex[c>>4]; output[pos++]=hex[c&15];
      }
    }
    if (textRx) output[pos++]='"';
    output[pos]=0;
    Serial.println(output);
  }
  void processReceive() {
    if (!rxQueue || !ready) return;
    RxEvent e;
    // Bound per-loop processing, leaving time for serial commands and TX.
    for (unsigned i=0; i<4 && xQueueReceive(rxQueue,&e,0)==pdTRUE; ++i) {
      ++rxCount;
      blink();
      if (validUnicast(e.src)) recordPeer(e.src,e.rssi,e.receivedAt);
      if (!broadcast && haveDest && equalMac(dest,e.src)) {
        peerSeen=true; peerRssi=e.rssi; peerLastRx=e.receivedAt;
      }
      if (isControl(e.data,e.len)) {
        // Only accept control frames addressed directly to this dongle.
        if (!equalMac(e.dst,ownMac) || !validUnicast(e.src)) continue;
        uint32_t token=getToken(e.data);
        if (e.data[8]==PING_REQ) queueReply(e.src,0,token);
        else if (pingPending && equalMac(e.src,pingMac) && token==pingToken &&
                 e.receivedAt-pingStarted<=PING_TIMEOUT_MS)
          finishPing(PingResult::PONG,e.receivedAt-pingStarted);
        continue;
      }
      if (handleV2(e)) continue;
      deliver(e,e.data,e.len);
    }
  }

  void resetObservations() {
    lastTx=Result::NONE;
    lastTxKind=Kind::NONE;
    lastPing=PingResult::NONE;
    peerSeen=false;
    pingRtt=0;
    lastAck="NONE";
  }
  void printDestination() {
    Serial.print("+DEST:");
    if (auto mac=target()) printMac(mac); else Serial.print("NONE");
    Serial.println();
  }
  void showStatus() {
    Serial.printf("+STATUS:RADIO=%s,MODE=%s,CHANNEL=%u,MTU=%u,MAX_MTU=%u,ESPNOW=%lu\n",
                  !ready?"ERROR":fault?"FAULT":"READY",broadcast?"BROADCAST":"UNICAST",
                  (unsigned)channel,(unsigned)mtu,(unsigned)nativeMtu,(unsigned long)nowVersion);
    printDestination();
    Serial.printf("+STATUS:BUSY=%u,PING_PENDING=%u,LAST_TX=%s,TX_KIND=%s",
                  tx.kind!=Kind::NONE?1u:0u,pingPending?1u:0u,resultName(lastTx),kindName(lastTxKind));
    if (lastTx!=Result::NONE) { Serial.print(",TX_MAC="); printMac(lastTxMac); }
    Serial.println();
    Serial.printf("+STATUS:PING=%s",pingName(lastPing));
    if (lastPing==PingResult::PONG) Serial.printf(",RTT_MS=%lu",(unsigned long)pingRtt);
    if (lastPing!=PingResult::NONE && lastPing!=PingResult::WAITING)
      Serial.printf(",PING_AGE_MS=%lu",(unsigned long)(millis()-pingFinished));
    if (peerSeen) Serial.printf(",PEER_RSSI_DBM=%d,PEER_RX_AGE_MS=%lu",
                              (int)peerRssi,(unsigned long)(millis()-peerLastRx));
    else Serial.print(",PEER_RSSI_DBM=NA,PEER_RX_AGE_MS=NA");
    Serial.println();
    Serial.printf("+STATUS:RELIABLE=%u,RETRIES=%u,APP_ACK=%s,APP_PENDING=%u,SCAN_PENDING=%u,USER_MAX=%u,ENCRYPTED=%u\n",
                  reliable?1u:0u,(unsigned)retries,lastAck,reliablePending?1u:0u,scanPending?1u:0u,
                  (unsigned)userLimit(), target() && keyIndex(target())>=0 ? 1u:0u);
    if (!ready) { Serial.print("+INITERROR:"); Serial.println(initError); }
    ok();
  }
  void showStats() {
    Serial.printf("+STATS:TX_OK=%lu,TX_FAIL=%lu,TX_REJECT=%lu,RX=%lu,RX_DROP=%lu,REPLY_DROP=%lu,CB_DROP=%lu\n",
                  (unsigned long)txOk,(unsigned long)txFailed,(unsigned long)txRejected,
                  (unsigned long)rxCount,(unsigned long)rxDropped.load(),
                  (unsigned long)replyDropped,(unsigned long)callbackDropped.load());
    Serial.printf("+STATS:APP_ACK=%lu,APP_FAIL=%lu,APP_RETRY=%lu,DUPLICATE=%lu,STREAM_DROP_BYTES=%lu\n",
                  (unsigned long)appAcked,(unsigned long)appFailed,(unsigned long)appRetried,
                  (unsigned long)duplicateCount,(unsigned long)streamDropped);
    ok();
  }
  void showHelp() {
    Serial.println("AT | AT+HELP | AT+VERSION? | AT+MAC? | AT+STATUS? | AT+STATS?");
    Serial.println("AT+DEST? | AT+DEST=XX:XX:XX:XX:XX:XX | AT+DEST=NONE");
    Serial.println("AT+MODE? | AT+MODE=UNICAST | AT+MODE=BROADCAST");
    Serial.println("AT+CHANNEL? | AT+CHANNEL=1..11 | AT+MTU? | AT+MTU=250/1470");
    Serial.println("AT+RXFORMAT? | AT+RXFORMAT=HEX/TEXT");
    Serial.println("AT+SEND=text | AT+SENDHEX=0102FF | AT+PING | AT+RESET");
    Serial.println("AT+RELIABLE=0/1 | AT+RETRIES=0..5 | AT+SCAN | AT+PEERS?");
    Serial.println("AT+PMK=32HEX | AT+KEY=32HEX/NONE | AT+KEY? | AT+PMK?");
    Serial.println("AT&W | ATZ | AT&F | ATO (escape with guarded +++)");
    ok();
  }

  void setDest(const char* arg) {
    if (!configAvailable()) return;
    if (eq(arg,"NONE")) {
      haveDest=false; broadcast=false; resetObservations(); ok(); return;
    }
    uint8_t mac[6];
    if (!parseMac(arg,mac)) { error("INVALID_MAC"); return; }
    if (isBroadcast(mac)) { broadcast=true; resetObservations(); ok(); return; }
    if (!validUnicast(mac)) { error("INVALID_UNICAST_MAC"); return; }
    memcpy(dest,mac,6);
    haveDest=true; broadcast=false;
    resetObservations(); ok();
  }
  void setMode(const char* arg) {
    if (!configAvailable()) return;
    if (eq(arg,"UNICAST")) broadcast=false;
    else if (eq(arg,"BROADCAST")) broadcast=true;
    else { error("INVALID_MODE"); return; }
    resetObservations(); ok();
  }
  void setChannel(const char* arg) {
    if (!configAvailable()) return;
    unsigned n;
    if (!parseNumber(arg,11,n) || n<1) { error("CHANNEL_1_TO_11"); return; }
    esp_err_t e=esp_wifi_set_channel(n,WIFI_SECOND_CHAN_NONE);
    if (e!=ESP_OK) { error(esp_err_to_name(e)); return; }
    channel=n;
    replyHead=replyCount=0;
    memset(known,0,sizeof(known));
    // Discard packets queued just before channel change.
    if (rxQueue) xQueueReset(rxQueue);
    resetObservations(); ok();
  }
  void setMtu(const char* arg) {
    if (!configAvailable()) return;
    unsigned n;
    if (!parseNumber(arg,MAX_PAYLOAD,n) || (n!=250 && n!=1470) || n>nativeMtu) {
      error("UNSUPPORTED_MTU"); return;
    }
    mtu=n; ok();
  }
  void userSend(const char* arg, bool isHex) {
    if (!configAvailable()) return;
    const uint8_t* mac=target();
    if (!mac) { error("NO_DEST"); return; }
    size_t len=strlen(arg);
    const uint8_t* data=reinterpret_cast<const uint8_t*>(arg);
    if (isHex) {
      if (len%2) { error("INVALID_HEX"); return; }
      len/=2;
      if (!len || len>mtu) { error("PAYLOAD_LENGTH"); return; }
      for (size_t i=0; i<len; ++i) {
        int a=nibble(arg[2*i]), b=nibble(arg[2*i+1]);
        if (a<0 || b<0) { error("INVALID_HEX"); return; }
        sendBuffer[i]=(a<<4)|b;
      }
      data=sendBuffer;
    }
    if (!len || len>userLimit()) { error("PAYLOAD_LENGTH"); return; }
    if (const char* e=sendUserData(data,len)) error(e);
    else ok();  // Accepted locally. The +TX event reports the later MAC result.
  }
  void userPing() {
    if (!configAvailable()) return;
    if (broadcast || !haveDest) { error("PING_REQUIRES_UNICAST_DEST"); return; }
    pingToken=esp_random();
    uint8_t packet[CONTROL_LEN];
    controlPacket(packet,PING_REQ,pingToken);
    pingStarted=millis();
    if (const char* e=startTx(Kind::PING,dest,packet,sizeof(packet))) { error(e); return; }
    memcpy(pingMac,dest,6);
    pingPending=true;
    pingRtt=0;
    lastPing=PingResult::WAITING;
    ok();
  }

  // ---------- Persistent settings and cryptographic peer registration ----------
  int keyIndex(const uint8_t* mac) const {
    for (unsigned i=0;i<MAX_KEYS;++i) if (keys[i].used && equalMac(keys[i].mac,mac)) return i;
    return -1;
  }
  static bool nonzero(const uint8_t* p, size_t n) {
    for(size_t i=0;i<n;++i) if(p[i]) return true;
    return false;
  }
  static bool parseKey(const char* s,uint8_t* key) {
    if(strlen(s)!=32) return false;
    for(unsigned i=0;i<16;++i) {
      int a=nibble(s[i*2]),b=nibble(s[i*2+1]);
      if(a<0 || b<0) return false;
      key[i]=(a<<4)|b;
    }
    return nonzero(key,16);
  }
  static void wipe(void* p,size_t n) {
    volatile uint8_t* b=static_cast<volatile uint8_t*>(p);
    while(n--) *b++=0;
  }
  esp_err_t installEncrypted(const uint8_t* mac,const uint8_t* lmk) {
    esp_now_peer_info_t info={};
    memcpy(info.peer_addr,mac,6);
    memcpy(info.lmk,lmk,16);
    info.channel=0;
    info.ifidx=WIFI_IF_STA;
    info.encrypt=true;
    esp_err_t e=esp_now_is_peer_exist(mac) ? esp_now_mod_peer(&info) : esp_now_add_peer(&info);
    wipe(info.lmk,16);
    return e;
  }
  void setPmk(const char* s) {
    if(!configAvailable()) return;
    uint8_t key[16]={};
    if(!parseKey(s,key)) { wipe(key,sizeof key); error("PMK_REQUIRES_32_NONZERO_HEX"); return; }
    for (const auto& k:keys) {
      if(k.used) {
        bool same=havePmk && memcmp(key,pmk,16)==0;
        wipe(key,sizeof key);
        if(same) ok(); else error("REMOVE_ENCRYPTED_PEERS_FIRST");
        return;
      }
    }
    esp_err_t e=esp_now_set_pmk(key);
    if(e!=ESP_OK) { wipe(key,sizeof key); error(esp_err_to_name(e)); return; }
    memcpy(pmk,key,16); havePmk=true;
    wipe(key,sizeof key); ok();
  }
  void showKey() {
    if(broadcast || !haveDest) { error("KEY_REQUIRES_UNICAST_DEST"); return; }
    Serial.print("+KEY:"); printMac(dest);
    Serial.println(keyIndex(dest)>=0?",SET":",NONE"); ok();
  }
  void setKey(const char* s) {
    if(!configAvailable()) return;
    if(broadcast || !haveDest) { error("KEY_REQUIRES_UNICAST_DEST"); return; }
    int idx=keyIndex(dest);
    if(eq(s,"NONE")) {
      if(idx>=0) {
        esp_err_t e=esp_now_del_peer(dest);
        if(e!=ESP_OK && e!=ESP_ERR_ESPNOW_NOT_FOUND) { error(esp_err_to_name(e)); return; }
        wipe(&keys[idx],sizeof(Key));
      }
      resetObservations(); ok(); return;
    }
    if(!havePmk) { error("SET_PMK_FIRST"); return; }
    uint8_t key[16]={};
    if(!parseKey(s,key)) { wipe(key,sizeof key); error("LMK_REQUIRES_32_NONZERO_HEX"); return; }
    if(idx<0) for(unsigned i=0;i<MAX_KEYS;++i) if(!keys[i].used){idx=i;break;}
    if(idx<0) { wipe(key,sizeof key); error("ENCRYPTED_PEER_TABLE_FULL"); return; }
    esp_err_t e=installEncrypted(dest,key);
    if(e!=ESP_OK) { wipe(key,sizeof key); error(esp_err_to_name(e)); return; }
    keys[idx].used=1; memcpy(keys[idx].mac,dest,6); memcpy(keys[idx].lmk,key,16);
    wipe(key,sizeof key); resetObservations(); ok();
  }
  static uint32_t snapshotHash(const Snapshot& s) {
    const uint8_t* b=reinterpret_cast<const uint8_t*>(&s);
    uint32_t hash=2166136261u;
    for(size_t i=0;i<offsetof(Snapshot,checksum);++i) { hash^=b[i]; hash*=16777619u; }
    return hash;
  }
  bool validateSnapshot(const Snapshot& s) const {
    if(s.magic!=0x454E4132u || s.schema!=2 || s.checksum!=snapshotHash(s)) return false;
    if(s.channel<1 || s.channel>11 || (s.mtu!=250 && s.mtu!=1470) ||
       s.haveDest>1 || s.broadcast>1 || s.textRx>1 || s.reliable>1 || s.havePmk>1 || s.retries>5) return false;
    if(s.haveDest && !validUnicast(s.dest)) return false;
    if(s.havePmk && !nonzero(s.pmk,16)) return false;
    for(unsigned i=0;i<MAX_KEYS;++i) {
      const Key& k=s.keys[i];
      if(k.used>1) return false;
      if(!k.used) continue;
      if(!s.havePmk || !validUnicast(k.mac) || !nonzero(k.lmk,16)) return false;
      for(unsigned j=0;j<i;++j) if(s.keys[j].used && equalMac(k.mac,s.keys[j].mac)) return false;
    }
    return true;
  }
  void loadConfig() {
    Preferences nvs;
    if(!nvs.begin("enat",true)) return;
    size_t n=nvs.getBytesLength("config");
    Snapshot saved={};
    bool read=n==sizeof(saved) && nvs.getBytes("config",&saved,sizeof saved)==sizeof(saved);
    nvs.end();
    if(!n) return;
    if(!read || !validateSnapshot(saved)) {
      wipe(&saved,sizeof saved); Serial.println("+WARN:INVALID_NVS_DEFAULTS"); return;
    }
    mtu=saved.mtu; channel=saved.channel; haveDest=saved.haveDest;
    broadcast=saved.broadcast; textRx=saved.textRx; reliable=saved.reliable; retries=saved.retries;
    havePmk=saved.havePmk; memcpy(dest,saved.dest,6);
    memcpy(pmk,saved.pmk,16); memcpy(keys,saved.keys,sizeof keys);
    wipe(&saved,sizeof saved);
  }
  void saveConfigCommand() {
    if(!configAvailable()) return;
    Snapshot s={};
    s.magic=0x454E4132u; s.schema=2; s.mtu=mtu; s.channel=channel;
    s.haveDest=haveDest; s.broadcast=broadcast; s.textRx=textRx; s.reliable=reliable;
    s.retries=retries; s.havePmk=havePmk;
    memcpy(s.dest,dest,6); memcpy(s.pmk,pmk,16); memcpy(s.keys,keys,sizeof keys);
    s.checksum=snapshotHash(s);
    Preferences nvs;
    if(!nvs.begin("enat",false)) { wipe(&s,sizeof s); error("NVS_OPEN"); return; }
    size_t written=nvs.putBytes("config",&s,sizeof s); nvs.end();
    wipe(&s,sizeof s);
    if(written!=sizeof s) error("NVS_WRITE"); else ok();
  }
  void eraseConfigCommand() {
    // Explicit factory reset can recover from invalid encrypted configuration.
    Preferences nvs;
    if(!nvs.begin("enat",false)) { error("NVS_OPEN"); return; }
    // Remove only this project's namespace contents, not other NVS namespaces.
    bool result=nvs.clear(); nvs.end();
    if(!result) { error("NVS_CLEAR"); return; }
    ok(); delay(100); ESP.restart();
  }

  // ---------- V2 wire protocol, reliable data and discovery ----------
  static void put32(uint8_t* p,uint32_t v) {
    for(unsigned i=0;i<4;++i) p[i]=(v>>(8*i))&0xff;
  }
  static uint32_t read32(const uint8_t* p) {
    uint32_t v=0;
    for(unsigned i=0;i<4;++i) v|=static_cast<uint32_t>(p[i])<<(8*i);
    return v;
  }
  void makeV2(uint8_t* data,uint8_t type,uint32_t id,uint32_t seq) const {
    memcpy(data,v2Magic,8); data[8]=type;
    put32(data+9,id); put32(data+13,seq);
  }
  bool isV2(const uint8_t* data,size_t n) const {
    if(n<V2_HEADER || memcmp(data,v2Magic,8)) return false;
    return data[8]==V2_DATA ? n>V2_HEADER :
           (data[8]>=V2_ACK && data[8]<=V2_ANNOUNCE && n==V2_HEADER);
  }
  size_t userLimit() const { return reliable && !broadcast ? mtu-V2_HEADER : mtu; }
  const char* sendUserData(const uint8_t* payload,size_t len) {
    const uint8_t* mac=target();
    if(!mac) return "NO_DEST";
    if(!ready || fault) return "RADIO_FAULT";
    if(tx.kind!=Kind::NONE || reliablePending || pingPending || scanPending) return "BUSY";
    if(!len || len>userLimit()) return "PAYLOAD_LENGTH";
    if(!reliable || broadcast) {
      if(isControl(payload,len) || isV2(payload,len)) return "RESERVED_CONTROL_FRAME";
      lastAck="NONE";
      return startTx(Kind::DATA,mac,payload,len);
    }
    appSequence=++nextSequence;
    makeV2(appPacket,V2_DATA,session,appSequence);
    memcpy(appPacket+V2_HEADER,payload,len);
    appLen=V2_HEADER+len;
    memcpy(appMac,mac,6);
    appAttempts=1;
    appAttemptAt=millis();
    if(const char* reason=startTx(Kind::RELIABLE,appMac,appPacket,appLen)) return reason;
    reliablePending=true;
    lastAck="WAITING";
    return nullptr;
  }
  void finishReliable(bool success,const char* result) {
    if(!reliablePending) return;
    reliablePending=false;
    lastAck=result;
    if(success) ++appAcked; else ++appFailed;
    if(!transparent) {
      Serial.print("+ACK:"); Serial.print(result); Serial.print(",");
      printMac(appMac); Serial.printf(",%lu,%u\n",(unsigned long)appSequence,(unsigned)appAttempts);
    }
  }
  void serviceReliable() {
    if(!reliablePending) return;
    if(fault) { finishReliable(false,"RADIO_FAULT"); return; }
    if(tx.kind!=Kind::NONE || millis()-appAttemptAt<ACK_TIMEOUT_MS) return;
    if(appAttempts>=retries+1) { finishReliable(false,"TIMEOUT"); return; }
    ++appAttempts; ++appRetried;
    appAttemptAt=millis();
    if(!transparent) Serial.printf("+RETRY:%lu,%u\n",(unsigned long)appSequence,(unsigned)appAttempts);
    if(const char* e=startTx(Kind::RELIABLE,appMac,appPacket,appLen)) {
      if(!transparent) Serial.printf("+RETRYERROR:%s\n",e);
    }
  }
  Known& recordPeer(const uint8_t* mac,int8_t rssi,uint32_t received) {
    int empty=-1,oldest=0;
    uint32_t age=0;
    for(unsigned i=0;i<MAX_KNOWN;++i) {
      Known& k=known[i];
      if(k.used && equalMac(k.mac,mac)) {
        k.seen=true; k.rssi=rssi; k.seenAt=received; return k;
      }
      if(!k.used && empty<0) empty=i;
      if(k.used && millis()-k.seenAt>=age) { age=millis()-k.seenAt; oldest=i; }
    }
    Known& k=known[empty>=0?empty:oldest];
    k={}; k.used=true; k.seen=true; memcpy(k.mac,mac,6); k.rssi=rssi; k.seenAt=received;
    return k;
  }
  void showPeers() {
    unsigned count=0;
    for(const auto& k:known) if(k.used) {
      Serial.print("+PEER:"); printMac(k.mac);
      Serial.printf(",RSSI=%d,AGE_MS=%lu,KEY=%s\n",(int)k.rssi,(unsigned long)(millis()-k.seenAt),keyIndex(k.mac)>=0?"SET":"NONE");
      ++count;
    }
    for(const auto& k:keys) if(k.used) {
      bool seen=false;
      for(const auto& x:known) if(x.used && equalMac(x.mac,k.mac)) seen=true;
      if(!seen) { Serial.print("+PEER:"); printMac(k.mac); Serial.println(",RSSI=NA,AGE_MS=NA,KEY=SET"); ++count; }
    }
    Serial.printf("+PEERS:%u\n",count); ok();
  }
  void startScan() {
    if(!configAvailable()) return;
    scanSequence=++nextSequence;
    uint8_t packet[V2_HEADER];
    makeV2(packet,V2_SCAN,session,scanSequence);
    if(const char* e=startTx(Kind::SCAN,broadcastMac,packet,sizeof packet)) { error(e); return; }
    scanStarted=millis(); scanCount=0; scanPending=true; ok();
  }
  void serviceScan() {
    if(scanPending && (fault || millis()-scanStarted>=SCAN_WINDOW_MS)) {
      scanPending=false;
      Serial.printf("+SCANDONE:%u,%s\n",(unsigned)scanCount,fault?"RADIO_FAULT":"OK");
    }
  }
  bool wasDelivered(const uint8_t* mac,uint32_t id,uint32_t seq) {
    for(const auto& d:duplicate)
      if(d.used && equalMac(d.mac,mac) && d.session==id && d.sequence==seq && millis()-d.seenAt<60000) return true;
    return false;
  }
  void rememberDelivery(const uint8_t* mac,uint32_t id,uint32_t seq) {
    unsigned slot=0;
    uint32_t age=0;
    for(unsigned i=0;i<MAX_DEDUP;++i) {
      if(!duplicate[i].used) { slot=i; break; }
      uint32_t a=millis()-duplicate[i].seenAt;
      if(a>=age){age=a;slot=i;}
    }
    Duplicate& d=duplicate[slot];
    d.used=true; memcpy(d.mac,mac,6); d.session=id; d.sequence=seq; d.seenAt=millis();
  }
  bool handleV2(const RxEvent& e) {
    if(!isV2(e.data,e.len)) return false;
    if(!validUnicast(e.src)) return true;
    uint8_t type=e.data[8];
    uint32_t id=read32(e.data+9),seq=read32(e.data+13);
    if(type==V2_SCAN) {
      if(isBroadcast(e.dst)) queueReply(e.src,V2_ANNOUNCE,id,seq,30+(esp_random()%100));
      return true;
    }
    if(!equalMac(e.dst,ownMac)) return true;
    if(type==V2_ANNOUNCE) {
      if(scanPending && id==session && seq==scanSequence && millis()-scanStarted<SCAN_WINDOW_MS) {
        Known& k=recordPeer(e.src,e.rssi,e.receivedAt);
        if(k.scanId!=scanSequence) {
          k.scanId=scanSequence; ++scanCount;
          Serial.print("+SCAN:"); printMac(e.src); Serial.printf(",%d\n",(int)e.rssi);
        }
      }
      return true;
    }
    if(type==V2_ACK) {
      if(reliablePending && equalMac(e.src,appMac) && id==session && seq==appSequence) finishReliable(true,"OK");
      return true;
    }
    // Ignore duplicate data but acknowledge it again; otherwise a lost ACK
    // would cause avoidable duplicate delivery to the USB host.
    if(wasDelivered(e.src,id,seq)) ++duplicateCount;
    else {
      if(!deliver(e,e.data+V2_HEADER,e.len-V2_HEADER)) return true;
      rememberDelivery(e.src,id,seq);
    }
    queueReply(e.src,V2_ACK,id,seq);
    return true;
  }
  bool deliver(const RxEvent& e,const uint8_t* data,size_t len) {
    if(transparent) {
      if(!broadcast && (!haveDest || !equalMac(e.src,dest))) return false;
      size_t n=Serial.write(data,len);
      if(n<len) streamDropped+=len-n;
      // An application ACK certifies acceptance by this firmware, not a
      // complete USB write or durable processing by the remote computer.
      return true;
    }
    Serial.print("+RECV:"); printMac(e.src); Serial.print(","); printMac(e.dst);
    Serial.printf(",%d,%u,%s,",(int)e.rssi,(unsigned)len,textRx?"TEXT":"HEX");
    printPayload(data,len);
    return true;
  }

  // ---------- Transparent, binary serial data mode ----------
  void enterTransparent() {
    if(!configAvailable()) return;
    if(!target()) { error("NO_DEST"); return; }
    transparent=true;
    streamLen=0; plusCount=0; skipLf=false; lastInputAt=millis();
    Serial.println("CONNECT");
  }
  void serviceEscape() {
    if(!transparent || !plusCount || millis()-lastInputAt<GUARD_MS) return;
    if(plusCount==3) {
      // Unsent local data is discarded, but an in-flight radio frame may
      // finish after the escape. Never interrupt the Wi-Fi callback.
      streamDropped+=streamLen;
      streamLen=0; plusCount=0; transparent=false; skipLf=false;
      Serial.println("OK");
    } else {
      uint8_t n=plusCount; plusCount=0;
      while(n--) appendStream('+');
    }
  }
  void appendStream(uint8_t c) {
    if(streamLen>=userLimit()) serviceTransparent(true);
    if(streamLen<userLimit()) streamBuffer[streamLen++]=c;
    else ++streamDropped;
  }
  void transparentChar(uint8_t c) {
    uint32_t now=millis();
    if(skipLf) {
      skipLf=false;
      if(c=='\n' && now-lastInputAt<30) { lastInputAt=now; return; }
    }
    if(plusCount) {
      if(c=='+' && plusCount<3) ++plusCount;
      else {
        uint8_t n=plusCount; plusCount=0;
        while(n--) appendStream('+');
        appendStream(c);
      }
    } else if(c=='+' && now-lastInputAt>=GUARD_MS) plusCount=1;
    else appendStream(c);
    lastInputAt=now;
  }
  void serviceTransparent(bool force=false) {
    if(!transparent || !streamLen || plusCount) return;
    if(!force && streamLen<userLimit() && millis()-lastInputAt<DATA_IDLE_MS) return;
    if(tx.kind!=Kind::NONE || reliablePending || pingPending || scanPending) return;
    size_t n=streamLen;
    const char* e=sendUserData(streamBuffer,n);
    if(e && eq(e,"BUSY")) return;
    if(e) streamDropped+=n;
    streamLen=0;
  }

  void command(const char* s) {
    if (eq(s,"AT")) { ok(); return; }
    if (eq(s,"AT+HELP") || eq(s,"AT+HELP?")) { showHelp(); return; }
    if (eq(s,"AT+VERSION?")) {
      Serial.printf("+VERSION:ESPNOW_AT,2.0.0,IDF=%s,ESPNOW=%lu\n",esp_get_idf_version(),(unsigned long)nowVersion);
      ok(); return;
    }
    if (eq(s,"AT+MAC?")) {
      if (!radioAvailable()) return;
      Serial.print("+MAC:"); printMac(ownMac); Serial.println(); ok(); return;
    }
    if (eq(s,"AT+STATUS?") || eq(s,"AT+STATUS")) { showStatus(); return; }
    if (eq(s,"AT+STATS?")) { showStats(); return; }
    if (eq(s,"AT+DEST?")) { printDestination(); ok(); return; }
    if (prefix(s,"AT+DEST=")) { setDest(s+8); return; }
    if (eq(s,"AT+MODE?")) { Serial.printf("+MODE:%s\n",broadcast?"BROADCAST":"UNICAST"); ok(); return; }
    if (prefix(s,"AT+MODE=")) { setMode(s+8); return; }
    if (eq(s,"AT+CHANNEL?")) { Serial.printf("+CHANNEL:%u\n",(unsigned)channel); ok(); return; }
    if (prefix(s,"AT+CHANNEL=")) { setChannel(s+11); return; }
    if (eq(s,"AT+MTU?")) { Serial.printf("+MTU:%u,%u,%u\n",(unsigned)mtu,(unsigned)nativeMtu,(unsigned)userLimit()); ok(); return; }
    if (prefix(s,"AT+MTU=")) { setMtu(s+7); return; }
    if (eq(s,"AT+RXFORMAT?")) { Serial.printf("+RXFORMAT:%s\n",textRx?"TEXT":"HEX"); ok(); return; }
    if (prefix(s,"AT+RXFORMAT=")) {
      if (eq(s+12,"HEX")) textRx=false;
      else if (eq(s+12,"TEXT")) textRx=true;
      else { error("INVALID_RXFORMAT"); return; }
      ok(); return;
    }
    if (prefix(s,"AT+SENDHEX=")) { userSend(s+11,true); return; }
    if (prefix(s,"AT+SEND=")) { userSend(s+8,false); return; }
    if (eq(s,"AT+PING")) { userPing(); return; }
    if (eq(s,"AT+SCAN")) { startScan(); return; }
    if (eq(s,"AT+PEERS?")) { showPeers(); return; }
    if (eq(s,"AT+RELIABLE?")) { Serial.printf("+RELIABLE:%u\n",reliable?1u:0u); ok(); return; }
    if (prefix(s,"AT+RELIABLE=")) {
      if (!configAvailable()) return;
      unsigned n; if (!parseNumber(s+12,1,n)) { error("RELIABLE_0_OR_1"); return; }
      reliable=n; lastAck="NONE"; ok(); return;
    }
    if (eq(s,"AT+RETRIES?")) { Serial.printf("+RETRIES:%u\n",(unsigned)retries); ok(); return; }
    if (prefix(s,"AT+RETRIES=")) {
      if (!configAvailable()) return;
      unsigned n; if (!parseNumber(s+11,5,n)) { error("RETRIES_0_TO_5"); return; }
      retries=n; ok(); return;
    }
    if (eq(s,"AT+PMK?")) { Serial.printf("+PMK:%s\n",havePmk?"SET":"NONE"); ok(); return; }
    if (prefix(s,"AT+PMK=")) { setPmk(s+7); return; }
    if (eq(s,"AT+KEY?")) { showKey(); return; }
    if (prefix(s,"AT+KEY=")) { setKey(s+7); return; }
    if (eq(s,"AT&W")) { saveConfigCommand(); return; }
    if (eq(s,"AT&F")) { eraseConfigCommand(); return; }
    if (eq(s,"ATO")) { enterTransparent(); return; }
    if (eq(s,"AT+RESET") || eq(s,"ATZ")) { ok(); delay(100); ESP.restart(); return; }
    error("UNKNOWN_COMMAND");
  }
  void readChar(char c) {
    if (c=='\r' || c=='\n') {
      if (badLine) error("LINE_OVERFLOW_OR_INVALID_BYTE");
      else if (lineLen) {
        line[lineLen]=0;
        command(line);
        if (transparent && c=='\r') skipLf=true;
      }
      memset(line,0,lineLen); lineLen=0; badLine=false;
      return; // the LF of CRLF sees an empty line
    }
    if (badLine) return;
    if (c==0 || lineLen>=LINE_CAP-1) { badLine=true; return; }
    line[lineLen++]=c;
  }
};

Dongle* Dongle::instance=nullptr;
Dongle dongle;

void setup() { dongle.begin(); }
void loop() { dongle.tick(); }
