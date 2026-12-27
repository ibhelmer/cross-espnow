#pragma once
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <deque>
#include <vector>
#include <array>
#include <algorithm>
#include <cassert>
#include <map>

static uint32_t clockMs=100;
inline uint32_t millis(){return clockMs;}
inline void delay(unsigned n){clockMs+=n;}
#define OUTPUT 1
#define HIGH 1
#define LOW 0
inline void pinMode(int,int){}
inline void digitalWrite(int,int){}
struct FakeSerial {
  std::deque<char> input;
  std::string output;
  void begin(int){}
  int available(){return input.size();}
  int read(){if(input.empty())return -1; char c=input.front(); input.pop_front(); return static_cast<unsigned char>(c);}
  void print(const char* s){output+=s;}
  size_t write(const uint8_t* d,size_t n){output.append(reinterpret_cast<const char*>(d),n);return n;}
  void println(const char* s=""){output+=s;output+="\r\n";}
  void printf(const char* fmt,...){char b[8192]; va_list a; va_start(a,fmt); vsnprintf(b,sizeof b,fmt,a);va_end(a);output+=b;}
} Serial;
struct FakeESP { bool restarted=false; void restart(){restarted=true;} } ESP;
#define WIFI_STA 1
#define WIFI_IF_STA 0
#define WIFI_SECOND_CHAN_NONE 0
struct FakeWiFi {
  bool mode(int){return true;} void setAutoReconnect(bool){}
  bool disconnect(bool,bool){return true;} bool setSleep(bool){return true;}
} WiFi;
#define ESP_IDF_VERSION_MAJOR 5
#define ESP_OK 0
#define ESP_ERR_ESPNOW_NOT_FOUND 3
#define ESP_ERR_ESPNOW_EXIST 4
#define ESP_ERR_ESPNOW_ARG 5
typedef int esp_err_t;
const char* esp_err_to_name(int e){ return e==0?"ESP_OK":"ESP_ERROR"; }
inline const char* esp_get_idf_version(){return "MOCK";}
inline uint32_t esp_random(){return 0x12345678;}
static const uint8_t own[6]={0x02,0,0,0,0,1};
static uint8_t radioChannel=6;
inline int esp_wifi_set_channel(uint8_t n,int){radioChannel=n;return 0;}
inline int esp_wifi_get_mac(int,uint8_t* m){memcpy(m,own,6);return 0;}

#ifndef OLD_API
#define ESP_NOW_MAX_DATA_LEN_V2 1470
#endif
struct wifi_pkt_rx_ctrl_t { int8_t rssi; };
struct esp_now_recv_info_t {
  uint8_t* src_addr; uint8_t* des_addr; wifi_pkt_rx_ctrl_t* rx_ctrl;
};
struct esp_now_send_info_t {};
enum esp_now_send_status_t { ESP_NOW_SEND_SUCCESS, ESP_NOW_SEND_FAIL };
typedef void(*esp_now_recv_cb_t)(const esp_now_recv_info_t*,const uint8_t*,int);
#ifdef OLD_API
typedef void(*esp_now_send_cb_t)(const uint8_t*,esp_now_send_status_t);
#else
typedef void(*esp_now_send_cb_t)(const esp_now_send_info_t*,esp_now_send_status_t);
#endif
static esp_now_send_cb_t sendCB=nullptr;
static esp_now_recv_cb_t recvCB=nullptr;
static std::vector<std::array<uint8_t,6>> peers;
static std::array<uint8_t,6> sentTo;
static std::vector<uint8_t> sent;
static int sendCalls=0;
static bool rejectSend=false;
static std::map<std::array<uint8_t,6>,bool> encryptedPeers;
static bool pmkSet=false;
struct esp_now_peer_info_t { uint8_t peer_addr[6]; int ifidx; uint8_t channel; bool encrypt; uint8_t lmk[16]; };
inline int esp_now_init(){return 0;}
inline int esp_now_get_version(uint32_t* v){
#ifdef OLD_API
  *v=1;
#else
  *v=2;
#endif
  return 0;
}
inline int esp_now_register_recv_cb(esp_now_recv_cb_t cb){recvCB=cb;return 0;}
inline int esp_now_register_send_cb(esp_now_send_cb_t cb){sendCB=cb;return 0;}
inline bool esp_now_is_peer_exist(const uint8_t* mac){
  for(const auto& p:peers)if(memcmp(p.data(),mac,6)==0)return true; return false;
}
inline int esp_now_set_pmk(const uint8_t*){pmkSet=true;return 0;}
inline int esp_now_mod_peer(const esp_now_peer_info_t* p){
  if(!esp_now_is_peer_exist(p->peer_addr))return ESP_ERR_ESPNOW_NOT_FOUND;
  std::array<uint8_t,6> a;memcpy(a.data(),p->peer_addr,6);encryptedPeers[a]=p->encrypt;return 0;
}
inline int esp_now_add_peer(const esp_now_peer_info_t* p){
  if(esp_now_is_peer_exist(p->peer_addr))return ESP_ERR_ESPNOW_EXIST;
  std::array<uint8_t,6> a;memcpy(a.data(),p->peer_addr,6);peers.push_back(a);encryptedPeers[a]=p->encrypt;return 0;
}
inline int esp_now_del_peer(const uint8_t* mac){
  for(auto it=peers.begin();it!=peers.end();++it)if(!memcmp(it->data(),mac,6)){encryptedPeers.erase(*it);peers.erase(it);return 0;}
  return ESP_ERR_ESPNOW_NOT_FOUND;
}
inline int esp_now_send(const uint8_t* mac,const uint8_t* data,size_t n){
  if(rejectSend || !esp_now_is_peer_exist(mac))return ESP_ERR_ESPNOW_ARG;
  memcpy(sentTo.data(),mac,6);sent.assign(data,data+n);++sendCalls;return 0;
}
struct Queue { size_t capacity,item;std::deque<std::vector<uint8_t>> entries; };
typedef Queue* QueueHandle_t;
#define pdTRUE 1
inline QueueHandle_t xQueueCreate(size_t n,size_t size){return new Queue{n,size,{}};}
inline int xQueueSend(QueueHandle_t q,const void* p,int){
  if(q->entries.size()>=q->capacity)return 0;
  auto b=static_cast<const uint8_t*>(p);q->entries.emplace_back(b,b+q->item);return 1;
}
inline int xQueueReceive(QueueHandle_t q,void* p,int){
  if(q->entries.empty())return 0;
  memcpy(p,q->entries.front().data(),q->item);q->entries.pop_front();return 1;
}
inline int xQueueReset(QueueHandle_t q){q->entries.clear();return 1;}

static std::vector<uint8_t> nvsConfig;
struct Preferences {
  bool begin(const char*,bool){return true;}
  void end(){}
  size_t getBytesLength(const char*){return nvsConfig.size();}
  size_t getBytes(const char*,void* dst,size_t n){if(n!=nvsConfig.size())return 0;memcpy(dst,nvsConfig.data(),n);return n;}
  size_t putBytes(const char*,const void* src,size_t n){auto p=static_cast<const uint8_t*>(src);nvsConfig.assign(p,p+n);return n;}
  bool clear(){nvsConfig.clear();return true;}
};
