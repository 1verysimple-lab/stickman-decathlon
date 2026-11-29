/*
 * Zero-config ESP-NOW 2-Player Head-to-Head link for ESP-Mosaico (ESP32-S31).
 * Uses broadcast frames on fixed Wi-Fi channel 1 so any two boards in 2P RACE
 * pair automatically with deterministic host election by MAC address.
 */

#include <string.h>
#include "net.h"
#include "esp_wifi.h"
#include "esp_now.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "net";

#define NET_MAGIC       0x4B594B32u  /* "KYK2" */
#define PKT_LOBBY       1
#define PKT_STATE       2
#define PEER_TIMEOUT_US 3000000LL

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t type;
    uint8_t flags;      /* bit 0 = ready, bit 1 = start_go */
    uint16_t seq;
    float d;
    float v;
    float paddle;
    float yaw;
    float fin;
} net_pkt_t;

static const uint8_t s_bcast_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static bool s_active;
static bool s_inited_once;
static uint8_t s_my_mac[6];
static uint8_t s_peer_mac[6];
static bool s_have_peer;
static int64_t s_last_rx_us;
static uint16_t s_seq;
static net_peer_t s_peer;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (!info || !data || len != (int)sizeof(net_pkt_t)) {
        return;
    }
    net_pkt_t pkt;
    memcpy(&pkt, data, sizeof(pkt));
    if (pkt.magic != NET_MAGIC) {
        return;
    }
    if (memcmp(info->src_addr, s_my_mac, 6) == 0) {
        return;
    }

    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    if (!s_have_peer || (now - s_last_rx_us) > PEER_TIMEOUT_US) {
        memcpy(s_peer_mac, info->src_addr, 6);
        s_have_peer = true;
    }
    if (memcmp(info->src_addr, s_peer_mac, 6) == 0) {
        s_last_rx_us = now;
        s_peer.connected = true;
        s_peer.is_host = (memcmp(s_my_mac, s_peer_mac, 6) > 0);
        if (info->rx_ctrl) {
            s_peer.rssi = info->rx_ctrl->rssi;
        }
        if (pkt.type == PKT_LOBBY) {
            s_peer.peer_ready = (pkt.flags & 1) != 0;
            if (pkt.flags & 2) {
                s_peer.race_start = true;
            }
        } else if (pkt.type == PKT_STATE) {
            s_peer.d = pkt.d;
            s_peer.v = pkt.v;
            s_peer.paddle = pkt.paddle;
            s_peer.yaw = pkt.yaw;
            s_peer.fin = pkt.fin;
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

bool net_start(void)
{
    if (s_active) {
        return true;
    }

    if (!s_inited_once) {
        esp_err_t err = esp_netif_init();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "netif init failed: %s", esp_err_to_name(err));
            return false;
        }
        err = esp_event_loop_create_default();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "event loop failed: %s", esp_err_to_name(err));
            return false;
        }
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        if (esp_wifi_init(&cfg) != ESP_OK) {
            ESP_LOGE(TAG, "wifi init failed");
            return false;
        }
        esp_wifi_set_storage(WIFI_STORAGE_RAM);
        esp_wifi_set_mode(WIFI_MODE_STA);
        s_inited_once = true;
    }

    if (esp_wifi_start() != ESP_OK) {
        ESP_LOGE(TAG, "wifi start failed");
        return false;
    }
    esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
    esp_wifi_get_mac(WIFI_IF_STA, s_my_mac);

    if (esp_now_init() != ESP_OK) {
        ESP_LOGE(TAG, "esp_now init failed");
        esp_wifi_stop();
        return false;
    }
    esp_now_register_recv_cb(on_recv);

    esp_now_peer_info_t peer = {0};
    memcpy(peer.peer_addr, s_bcast_mac, 6);
    peer.channel = 1;
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = false;
    esp_now_add_peer(&peer);

    portENTER_CRITICAL(&s_lock);
    memset(&s_peer, 0, sizeof(s_peer));
    s_peer.fin = -1.0f;
    s_have_peer = false;
    s_last_rx_us = 0;
    portEXIT_CRITICAL(&s_lock);

    s_active = true;
    ESP_LOGI(TAG, "ESP-NOW 2P active (MAC %02X:%02X:%02X:%02X:%02X:%02X)",
             s_my_mac[0], s_my_mac[1], s_my_mac[2], s_my_mac[3], s_my_mac[4], s_my_mac[5]);
    return true;
}

void net_stop(void)
{
    if (!s_active) {
        return;
    }
    esp_now_deinit();
    esp_wifi_stop();
    s_active = false;
    portENTER_CRITICAL(&s_lock);
    memset(&s_peer, 0, sizeof(s_peer));
    s_have_peer = false;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "ESP-NOW 2P stopped");
}

bool net_active(void)
{
    return s_active;
}

void net_reset_race(void)
{
    portENTER_CRITICAL(&s_lock);
    s_peer.peer_ready = false;
    s_peer.race_start = false;
    s_peer.d = 0.0f;
    s_peer.v = 0.0f;
    s_peer.paddle = 0.0f;
    s_peer.yaw = 0.0f;
    s_peer.fin = -1.0f;
    portEXIT_CRITICAL(&s_lock);
}

void net_send_lobby(bool ready, bool start_go)
{
    if (!s_active) return;
    net_pkt_t pkt = {
        .magic = NET_MAGIC,
        .type = PKT_LOBBY,
        .flags = (uint8_t)((ready ? 1 : 0) | (start_go ? 2 : 0)),
        .seq = ++s_seq,
        .fin = -1.0f,
    };
    esp_now_send(s_bcast_mac, (const uint8_t *)&pkt, sizeof(pkt));
}

void net_send_state(float d, float v, float paddle, float yaw, float fin)
{
    if (!s_active) return;
    net_pkt_t pkt = {
        .magic = NET_MAGIC,
        .type = PKT_STATE,
        .flags = 0,
        .seq = ++s_seq,
        .d = d,
        .v = v,
        .paddle = paddle,
        .yaw = yaw,
        .fin = fin,
    };
    esp_now_send(s_bcast_mac, (const uint8_t *)&pkt, sizeof(pkt));
}

void net_get_peer(net_peer_t *out)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    if (s_have_peer && (now - s_last_rx_us) > PEER_TIMEOUT_US) {
        s_peer.connected = false;
        s_peer.peer_ready = false;
    }
    *out = s_peer;
    portEXIT_CRITICAL(&s_lock);
}
