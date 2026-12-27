// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
// Desktop tests using mocked Arduino/ESP-IDF APIs; not a hardware test.
#include "../ESPNow_AT_Dongle/ESPNow_AT_Dongle.ino"
#include <iostream>

static std::string command(const std::string& c, const std::string& terminator="\r\n"){
  Serial.output.clear();
  for(char b:c+terminator)Serial.input.push_back(b);
  do {loop();} while(Serial.available());
  return Serial.output;
}
static void expect(const std::string& result,const std::string& wanted){
  if(result.find(wanted)==std::string::npos){
    std::cerr<<"Expected: "<<wanted<<"\nActual: "<<result<<"\n";std::abort();
  }
}
static void complete(esp_now_send_status_t status){
  Serial.output.clear();
  sendCB(nullptr,status);
  loop();
}
static uint8_t remote[6]={0x02,0,0,0,0,2};
static uint8_t other[6]={0x02,0,0,0,0,3};
static void receive(const uint8_t* src,const uint8_t* dst,const std::vector<uint8_t>& data){
  wifi_pkt_rx_ctrl_t ctrl{-55};
  esp_now_recv_info_t info{const_cast<uint8_t*>(src),const_cast<uint8_t*>(dst),&ctrl};
  recvCB(&info,data.data(),data.size());
}
int main(){
  setup();
  expect(Serial.output,"+READY:ESPNOW_AT,2.0.0");
  assert(radioChannel==6 && peers.size()==1);
  expect(command("at"),"OK");
  expect(command("AT+RELIABLE=0"),"OK");
  expect(command("AT+MAC?","\n"),"02:00:00:00:00:01");
  expect(command("AT+SEND=hello"),"ERROR:NO_DEST");
  expect(command("AT+DEST=01:00:00:00:00:02"),"ERROR:INVALID_UNICAST_MAC");
  expect(command("AT+DEST=02:00:00:00:00:01"),"ERROR:INVALID_UNICAST_MAC");
  expect(command("AT+DEST=02:00:00:00:00:02"),"OK");
  expect(command("AT+DEST?"),"02:00:00:00:00:02");
  expect(command("AT+SEND=hello, world  "),"OK");
  assert(std::string(sent.begin(),sent.end())=="hello, world  ");
  assert(!memcmp(sentTo.data(),remote,6));
  expect(command("AT+STATUS?"),"LAST_TX=PENDING");
  expect(command("AT+SEND=blocked"),"ERROR:BUSY");
  complete(ESP_NOW_SEND_SUCCESS);
  expect(Serial.output,"+TX:DATA,02:00:00:00:00:02,MAC_OK");
  assert(peers.size()==1);
  expect(command("AT+SENDHEX=0"),"ERROR:INVALID_HEX");
  expect(command("AT+SENDHEX=XY"),"ERROR:INVALID_HEX");
  expect(command("AT+SENDHEX=000AFF"),"OK");
  assert((sent==std::vector<uint8_t>{0,10,255}));
  complete(ESP_NOW_SEND_FAIL);
  expect(Serial.output,",FAILED");
  expect(command("AT+MODE=BROADCAST"),"OK");
  expect(command("AT+PING"),"ERROR:PING_REQUIRES_UNICAST_DEST");
  expect(command("AT+SEND=all"),"OK");
  for(auto b:sentTo)assert(b==255);
  complete(ESP_NOW_SEND_SUCCESS);
  expect(Serial.output,"BROADCAST_SENT");
  expect(command("AT+MODE=UNICAST"),"OK");
  expect(command("AT+DEST?"),"02:00:00:00:00:02");
  expect(command("AT+CHANNEL=11"),"OK");
  assert(radioChannel==11);
  expect(command("AT+CHANNEL=14"),"ERROR:CHANNEL_1_TO_11");
  expect(command("AT+RXFORMAT=TEXT"),"OK");
  Serial.output.clear();
  receive(remote,own,{'A','"',0,255,'\\'});loop();
  expect(Serial.output,"+RECV:02:00:00:00:00:02,02:00:00:00:00:01,-55,5,TEXT,\"A\\\"\\x00\\xFF\\\\\"");
  expect(command("AT+STATUS?"),"PEER_RSSI_DBM=-55");
  expect(command("AT+RXFORMAT=HEX"),"OK");
  Serial.output.clear();
  receive(remote,own,{0,10,255});loop();
  expect(Serial.output,",3,HEX,000AFF");
  expect(command("AT+PING"),"OK");
  auto request=sent;
  assert(request.size()==13 && request[8]==1);
  complete(ESP_NOW_SEND_SUCCESS);
  auto ack=request;ack[8]=2;
  receive(other,own,ack);loop(); // wrong sender
  expect(command("AT+STATUS?"),"PING=WAITING");
  ack[9]^=1;receive(remote,own,ack);loop(); // wrong token
  expect(command("AT+STATUS?"),"PING=WAITING");
  ack[9]^=1;receive(remote,own,ack);Serial.output.clear();loop();
  expect(Serial.output,"+PING:PONG,02:00:00:00:00:02,");
  expect(command("AT+STATUS?"),"PING=PONG");
  receive(remote,own,request);loop(); // automatic reply
  assert(sent==ack && !memcmp(sentTo.data(),remote,6));
  complete(ESP_NOW_SEND_SUCCESS);
  expect(command("AT+PING"),"OK");
  complete(ESP_NOW_SEND_SUCCESS);
  clockMs+=3001;
  Serial.output.clear();loop();
  expect(Serial.output,"+PING:TIMEOUT");
  expect(command("AT+SEND="+std::string(251,'a')),"ERROR:PAYLOAD_LENGTH");
#ifdef OLD_API
  expect(command("AT+MTU=1470"),"ERROR:UNSUPPORTED_MTU");
#else
  expect(command("AT+MTU=1470"),"OK");
  expect(command("AT+SENDHEX="+std::string(2940,'A')),"OK");
  assert(sent.size()==1470);
  complete(ESP_NOW_SEND_SUCCESS);
#endif
  expect(command(std::string(4000,'x')),"ERROR:LINE_OVERFLOW_OR_INVALID_BYTE");
  expect(command("AT"),"OK");
  rejectSend=true;
  expect(command("AT+SEND=reject"),"ERROR:ESP_ERROR");
  assert(peers.size()==1);
  rejectSend=false;
  expect(command("AT+SEND=test"),"OK");
  clockMs+=3001;
  Serial.output.clear();loop();
  expect(Serial.output,"+RADIOFAULT:CALLBACK_TIMEOUT");
  complete(ESP_NOW_SEND_SUCCESS); // late callback cannot complete future data
  expect(command("AT+SEND=blocked"),"ERROR:RADIO_FAULT_USE_AT+RESET");
  expect(command("AT+STATUS?"),"RADIO=FAULT");
  expect(command("AT+RESET"),"OK");
  assert(ESP.restarted);
  std::cout<<"All mock tests passed.\n";
}
