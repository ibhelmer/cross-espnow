// Copyright 2026 Ib Helmer Nielsen
// SPDX-License-Identifier: Apache-2.0
#include "cross_espnow/bridge_wire.h"
#include "driver/uart.h"
#include "esp_event.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"

#define PORT UART_NUM_0
#define CHANNEL CONFIG_CROSS_ESPNOW_CHANNEL
// ESP-IDF 5.4.2 and later in the 5.4 series provide ESP-NOW v2.
#define RADIO_MAX ESP_NOW_MAX_DATA_LEN_V2
_Static_assert(RADIO_MAX == CE_RADIO_MAX_V2, "Use ESP-IDF 5.4.2 or newer in 5.4.x (1470-byte limit)");
#define RX_QUEUE_DEPTH 8u
static QueueHandle_t rx_queue;
static SemaphoreHandle_t ready_to_send;
static uint8_t mac[6];

static void on_rx(const esp_now_recv_info_t* info,const uint8_t* data,int len) {
    if (!info || !info->src_addr || !info->des_addr || !data || len<0 || len>(int)RADIO_MAX) return;
    ce_message msg={.type=CE_RX,.size=12u+(size_t)len};
    memcpy(msg.data,info->src_addr,6);
    memcpy(msg.data+6,info->des_addr,6);
    memcpy(msg.data+12,data,(size_t)len);
    // Never block the Wi-Fi task or allocate unbounded memory.
    (void)xQueueSend(rx_queue,&msg,0);
}
// ESP-IDF 5.4.x signature. Later SDKs may require a different callback.
static void on_tx(const uint8_t* dest,esp_now_send_status_t status) {
    (void)dest; (void)status;
    (void)xSemaphoreGive(ready_to_send);
}
static void reply(const ce_message* msg) {
    uint8_t wire[CE_MAX_WIRE+1]={0};
    const size_t n=ce_pack(msg,wire+1);
    if (n) (void)uart_write_bytes(PORT,wire,n+1);
}
static void handle(const ce_message* msg) {
    ce_message response={.id=msg->id};
    if (msg->type==CE_HELLO && msg->size==0) {
        response.type=CE_INFO; response.size=10;
        response.data[0]=CE_WIRE_VERSION; response.data[1]=CHANNEL;
        memcpy(response.data+2,mac,6);
        response.data[8]=(uint8_t)RADIO_MAX;
        response.data[9]=(uint8_t)(RADIO_MAX>>8);
    } else if (msg->type==CE_SEND) {
        response.type=CE_STATUS; response.size=1;
        if (msg->size<=6 || msg->size>6+RADIO_MAX) response.data[0]=1;
        else if (xSemaphoreTake(ready_to_send,pdMS_TO_TICKS(500))!=pdTRUE)
            response.data[0]=3; // previous radio packet still in progress
        else {
            esp_err_t err=ESP_OK;
            if (!esp_now_is_peer_exist(msg->data)) {
                esp_now_peer_info_t peer={0};
                memcpy(peer.peer_addr,msg->data,6);
                peer.channel=CHANNEL;
                peer.ifidx=WIFI_IF_STA;
                peer.encrypt=false;
                err=esp_now_add_peer(&peer);
            }
            if (err==ESP_OK) err=esp_now_send(msg->data,msg->data+6,msg->size-6);
            if (err!=ESP_OK) {
                response.data[0]=2;
                (void)xSemaphoreGive(ready_to_send);
            }
            // Status 0 means accepted by the ESP-IDF API (not a MAC/app ACK).
        }
    } else return;
    reply(&response);
}
void app_main(void) {
    esp_err_t nvs=nvs_flash_init();
    if (nvs==ESP_ERR_NVS_NO_FREE_PAGES || nvs==ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs=nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t wifi=WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_channel(CHANNEL,WIFI_SECOND_CHAN_NONE));
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA,mac));
    rx_queue=xQueueCreate(RX_QUEUE_DEPTH,sizeof(ce_message));
    ready_to_send=xSemaphoreCreateBinary();
    ESP_ERROR_CHECK((rx_queue && ready_to_send)?ESP_OK:ESP_ERR_NO_MEM);
    (void)xSemaphoreGive(ready_to_send);
    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(on_rx));
    ESP_ERROR_CHECK(esp_now_register_send_cb(on_tx));
    uart_config_t cfg={
        .baud_rate=115200,.data_bits=UART_DATA_8_BITS,.parity=UART_PARITY_DISABLE,
        .stop_bits=UART_STOP_BITS_1,.flow_ctrl=UART_HW_FLOWCTRL_DISABLE,
        .source_clk=UART_SCLK_DEFAULT
    };
    ESP_ERROR_CHECK(uart_param_config(PORT,&cfg));
    ESP_ERROR_CHECK(uart_set_pin(PORT,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE,
                               UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(PORT,4096,4096,0,NULL,0));
    ce_parser parser={0};
    uint8_t input[512];
    ce_message msg;
    for (;;) {
        const int n=uart_read_bytes(PORT,input,sizeof(input),pdMS_TO_TICKS(20));
        for (int i=0;i<n;++i) {
            if (ce_feed(&parser,input[i],&msg)) handle(&msg);
        }
        // Send at most one queued receive record per iteration to keep
        // command handling responsive even with full-size frames.
        if (xQueueReceive(rx_queue,&msg,0)==pdTRUE) reply(&msg);
    }
}
