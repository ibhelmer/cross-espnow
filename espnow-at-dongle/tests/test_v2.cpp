// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
#include "../ESPNow_AT_Dongle/ESPNow_AT_Dongle.ino"
#include <iostream>
#include <new>
static uint8_t remote[6]={2,0,0,0,0,2};
static uint8_t other[6]={2,0,0,0,0,3};
static uint8_t bc[6]={255,255,255,255,255,255};
static std::string serial(const std::string& bytes) {
  Serial.output.clear();
  for(char b:bytes) Serial.input.push_back(b);
  do {loop();} while(Serial.available());
  return Serial.output;
}
static std::string cmd(const std::string& s){return serial(s+"\r\n");}
static void expect(const std::string& r,const std::string& v) {
  if(r.find(v)==std::string::npos) {std::cerr<<"Expected "<<v<<"\nActual "<<r<<"\n";std::abort();}
}
static std::string complete(esp_now_send_status_t st=ESP_NOW_SEND_SUCCESS) {
  Serial.output.clear(); sendCB(nullptr,st); loop(); return Serial.output;
}
static std::string rx(const uint8_t* src,const uint8_t* dst,const std::vector<uint8_t>& data){
  wifi_pkt_rx_ctrl_t ctrl{-51};
  esp_now_recv_info_t info{const_cast<uint8_t*>(src),const_cast<uint8_t*>(dst),&ctrl};
  Serial.output.clear();recvCB(&info,data.data(),data.size());loop();return Serial.output;
}
static void reboot() {
  dongle.~Dongle(); new (&dongle) Dongle();
  peers.clear(); encryptedPeers.clear(); pmkSet=false; ESP.restarted=false;
  Serial.input.clear();Serial.output.clear();setup();
}
static std::vector<uint8_t> header(uint8_t type,uint32_t id,uint32_t seq) {
  std::vector<uint8_t> frame={'E','N','A','T','V','2','!','!',type};
  for(unsigned i=0;i<4;++i)frame.push_back((id>>(8*i))&255);
  for(unsigned i=0;i<4;++i)frame.push_back((seq>>(8*i))&255);
  return frame;
}
static void advance(unsigned n){clockMs+=n;Serial.output.clear();loop();}
int main(){
  setup();
  expect(cmd("AT+DEST=02:00:00:00:00:02"),"OK");
  expect(cmd("AT+RELIABLE?"),"+RELIABLE:1");
  expect(cmd("AT+MTU?"),"+MTU:250,");
  expect(cmd("AT+SEND=hello"),"OK");
  assert(sent.size()==22 && sent[8]==1 && !memcmp(sent.data()+17,"hello",5));
  auto frame=sent;
  auto ack=frame;ack.resize(17);ack[8]=2;
  expect(complete(),"+TX:RELIABLE,02:00:00:00:00:02,MAC_OK");
  rx(other,own,ack);expect(cmd("AT+STATUS?"),"APP_ACK=WAITING");
  ack[13]^=1;rx(remote,own,ack);expect(cmd("AT+STATUS?"),"APP_ACK=WAITING");ack[13]^=1;
  int calls=sendCalls;
  advance(851);expect(Serial.output,"+RETRY:");assert(sendCalls==calls+1 && sent==frame);
  complete();
  expect(rx(remote,own,ack),"+ACK:OK,02:00:00:00:00:02,");
  expect(cmd("AT+STATUS?"),"APP_ACK=OK");

  // Lost acknowledgments do not duplicate host delivery.
  auto inbound=header(1,123,456);
  inbound.push_back(0);inbound.push_back(255);
  expect(rx(remote,own,inbound),",2,HEX,00FF");
  assert(sent==header(2,123,456));
  complete();
  std::string duplicate=rx(remote,own,inbound);
  assert(duplicate.find("+RECV:")==std::string::npos && sent==header(2,123,456));
  complete();
  expect(cmd("AT+STATS?"),"DUPLICATE=1");
  expect(cmd("AT+RETRIES=0"),"OK");
  expect(cmd("AT+SEND=timeout"),"OK");complete();advance(851);
  expect(Serial.output,"+ACK:TIMEOUT");
  expect(cmd("AT+SEND="+std::string(234,'X')),"ERROR:PAYLOAD_LENGTH");
  expect(cmd("AT+MODE=BROADCAST"),"OK");
  expect(cmd("AT+SEND=raw"),"OK");assert((sent==std::vector<uint8_t>{'r','a','w'}));complete();
  expect(cmd("AT+MODE=UNICAST"),"OK");

  // Discovery emits a single record per responder and queues an announcement.
  expect(cmd("AT+SCAN"),"OK");assert(sent[8]==3);
  auto discovery=sent;auto announce=sent;announce[8]=4;
  complete();
  expect(rx(remote,own,announce),"+SCAN:02:00:00:00:00:02,-51");
  assert(rx(remote,own,announce).find("+SCAN:")==std::string::npos);
  expect(rx(other,own,announce),"+SCAN:02:00:00:00:00:03,-51");
  advance(1601);expect(Serial.output,"+SCANDONE:2,OK");
  expect(cmd("AT+PEERS?"),"+PEER:02:00:00:00:00:03");
  rx(remote,bc,discovery);advance(131);assert(sent==announce);complete();

  // Key management and persisted configuration; never print key material.
  const std::string pmk="0123456789ABCDEF0123456789ABCDEF";
  const std::string lmk="FEDCBA9876543210FEDCBA9876543210";
  expect(cmd("AT+KEY="+lmk),"ERROR:SET_PMK_FIRST");
  expect(cmd("AT+PMK="+pmk),"OK");
  expect(cmd("AT+KEY="+lmk),"OK");assert(peers.size()==2 && pmkSet);
  std::string keyStatus=cmd("AT+KEY?");
  expect(keyStatus,",SET");assert(keyStatus.find(lmk)==std::string::npos);
  expect(cmd("AT+SEND=encrypted"),"OK");complete();advance(851);
  assert(peers.size()==2);
  expect(cmd("AT+CHANNEL=11"),"OK");
  expect(cmd("AT+RELIABLE=0"),"OK");
  expect(cmd("AT&W"),"OK");assert(!nvsConfig.empty());
  expect(cmd("ATZ"),"OK");assert(ESP.restarted);reboot();
  expect(cmd("AT+CHANNEL?"),"+CHANNEL:11");expect(cmd("AT+RELIABLE?"),"+RELIABLE:0");
  expect(cmd("AT+KEY?"),",SET");assert(peers.size()==2 && pmkSet);

  // Binary transparent mode, guard time and output suppression.
  expect(cmd("ATO"),"CONNECT");
  std::string raw("A\0B",3);
  assert(serial(raw).empty());advance(25);assert((sent==std::vector<uint8_t>{'A',0,'B'}));
  assert(complete().empty());
  assert(rx(remote,own,{0,10,255})==std::string("\x00\x0A\xFF",3));
  assert(rx(other,own,{1,2,3}).empty());
  assert(serial("+++").empty());advance(25);assert((sent==std::vector<uint8_t>{'+','+','+'}));complete();
  advance(1001);assert(serial("+++").empty());
  advance(1001);expect(Serial.output,"OK");
  expect(cmd("AT"),"OK");
  expect(cmd("AT+KEY=NONE"),"OK");assert(peers.size()==1);
  expect(cmd("AT&F"),"OK");assert(nvsConfig.empty() && ESP.restarted);
  reboot();expect(cmd("AT+CHANNEL?"),"+CHANNEL:6");expect(cmd("AT+DEST?"),"+DEST:NONE");
  expect(cmd("AT+RELIABLE?"),"+RELIABLE:1");
  std::cout<<"V2 reliability, discovery, key management, NVS and transparent tests passed.\n";
}
