/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "wifi_mgr.h"

#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>

#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "soc/soc_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/timers.h"

#include "link_events.h"

#include "config_store.h"

static const char *TAG = "link.wifi";

#define BIT_CONNECTED   BIT0
#define BIT_FAIL        BIT1
#define BIT_GOT_IP      BIT2

#define MAX_CACHED_SCANS 25
// Raw per-BSSID records to pull before collapsing to one entry per SSID.
// A dual-band/mesh network reports one BSSID per radio, so this is larger
// than the unique-SSID cap to avoid dropping a network whose BSSIDs are dense.
#define SCAN_MAX_RECORDS 40

static EventGroupHandle_t s_events;
static SemaphoreHandle_t s_scan_mutex = NULL;
static SemaphoreHandle_t s_cache_mutex = NULL;
// Guards s_bssid_cache / s_channel_hint: written by the scan path (holding
// s_scan_mutex) and invalidated by connect/restart from other tasks. Always
// taken after s_scan_mutex when both are held, never the other way round.
static SemaphoreHandle_t s_hint_mutex = NULL;
static esp_netif_t *s_sta_netif;
static bool s_inited = false;
static bool s_connecting = false;        // true during initial wifi_mgr_connect() call
// The network wifi_mgr_connect() is joining, for status screens.
static portMUX_TYPE s_join_lock = portMUX_INITIALIZER_UNLOCKED;
static char s_join_ssid[33];
static bool s_keep_connected = false;    // true once we've ever had a successful association
static atomic_bool s_connect_pending = ATOMIC_VAR_INIT(false);
// Not joined or joining: nothing for wifi_mgr_connect() to tear down first.
static atomic_bool s_sta_idle = ATOMIC_VAR_INIT(true);
static int s_retry = 0;
static int s_reconnect_backoff_ms = 1000;  // grows on consecutive failures
// Connectivity history: record only IP-up/down transitions, not every retry.
static bool s_has_ip = false;
static int64_t s_ip_lost_us = 0;
#define MAX_INITIAL_RETRY        3
#define RECONNECT_BACKOFF_MIN_MS 1000
#define RECONNECT_BACKOFF_MAX_MS 60000

static wifi_scan_entry_t s_cache[MAX_CACHED_SCANS];
static int s_cache_count = 0;

// Best-BSSID cache: stores the strongest BSSID seen per SSID from the most
// recent scan. wifi_mgr_connect uses this to target a specific AP with
// WIFI_FAST_SCAN, skipping the ~10s all-channel re-scan the driver does
// when selecting by signal across all BSSIDs.
typedef struct {
    char ssid[33];
    uint8_t bssid[6];
    int8_t rssi;
    uint8_t channel;
} bssid_cache_entry_t;

static bssid_cache_entry_t s_bssid_cache[MAX_CACHED_SCANS];
static int s_bssid_cache_count = 0;
static struct {
    char ssid[33];
    uint8_t channel;
} s_channel_hint;

static bool channel_hint_valid(uint8_t channel) {
    return (channel >= 1 && channel <= 13)
           || (channel >= 36 && channel <= 64 && channel % 4 == 0)
           || (channel >= 100 && channel <= 144 && channel % 4 == 0)
           || (channel >= 149 && channel <= 177 && (channel - 149) % 4 == 0);
}

static void reconnect_timer_cb(TimerHandle_t t) {
    if (!s_keep_connected) {
        /* wifi_mgr_disconnect()/restart() can race schedule_reconnect(): both
         * timer commands queue on the timer task, so a stop may be consumed
         * before this start ever fires. Re-check here, or the radio rejoins
         * the network the user just left. */
        ESP_LOGI(TAG, "reconnect skipped: no longer wanted");
        return;
    }
    ESP_LOGI(TAG, "reconnect attempt (post-association)");
    atomic_store(&s_sta_idle, false);
    esp_wifi_connect();
}

static TimerHandle_t s_reconnect_timer = NULL;

static void schedule_reconnect(void) {
    if (!s_reconnect_timer) {
        s_reconnect_timer = xTimerCreate("wifi_rcn",
                                         pdMS_TO_TICKS(s_reconnect_backoff_ms),
                                         pdFALSE, NULL, reconnect_timer_cb);
    } else {
        xTimerChangePeriod(s_reconnect_timer,
                           pdMS_TO_TICKS(s_reconnect_backoff_ms), 0);
    }
    xTimerStart(s_reconnect_timer, 0);
    ESP_LOGI(TAG, "reconnect scheduled in %dms", s_reconnect_backoff_ms);

    // Exponential backoff, capped.
    s_reconnect_backoff_ms *= 2;
    if (s_reconnect_backoff_ms > RECONNECT_BACKOFF_MAX_MS) {
        s_reconnect_backoff_ms = RECONNECT_BACKOFF_MAX_MS;
    }
}

#if CONFIG_MUSE_ENABLED
// A saved channel only says where the last AP was: on a mesh, the node found
// there can be a room too far, and a join to it limps along at -80 dBm. The
// fast scan skips APs weaker than this and goes on to the other channels.
#define FAST_SCAN_MIN_RSSI (-75)

// With no AP above the floor, take the strongest there is.
static bool drop_rssi_floor(uint8_t reason) {
    if (reason != WIFI_REASON_NO_AP_FOUND
        && reason != WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD) {
        return false;
    }
    wifi_config_t wc;
    if (esp_wifi_get_config(WIFI_IF_STA, &wc) != ESP_OK
        || wc.sta.threshold.rssi != FAST_SCAN_MIN_RSSI) {
        return false;
    }
    wc.sta.threshold.rssi = 0;
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    if (esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK) return false;
    ESP_LOGI(TAG, "no AP above %d dBm; joining the strongest",
             FAST_SCAN_MIN_RSSI);
    return true;
}
#else
static bool drop_rssi_floor(uint8_t reason) {
    (void)reason;
    return false;
}
#endif

// wifi_mgr_connect() pins the strongest BSSID from the last scan, and
// reconnects after an association reuse that config. Once that AP is gone
// (a mesh node unplugged, a new router), look for the network on every
// channel instead of retrying the vanished BSSID forever.
static bool unpin_bssid(uint8_t reason) {
    if (reason != WIFI_REASON_NO_AP_FOUND
        && reason != WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY
        && reason != WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD
        && reason != WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD) {
        return false;
    }
    wifi_config_t wc;
    if (esp_wifi_get_config(WIFI_IF_STA, &wc) != ESP_OK || !wc.sta.bssid_set) {
        return false;
    }
    wc.sta.bssid_set = false;
    memset(wc.sta.bssid, 0, sizeof(wc.sta.bssid));
    wc.sta.channel = 0;
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    if (esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK) return false;
    ESP_LOGI(TAG, "pinned AP not found; scanning every channel for the network");
    return true;
}

// Pin the station to a fixed address. The address comes from NVS first and
// from the build config only when NVS has none: releases are built with the
// CONFIG_HOMEHUB_STATIC_* strings empty, so a device that was given an address
// keeps it across OTA instead of dropping back to DHCP (which is what an OTA
// did to this board).
// Called from the STA_START handler: the netif and its DHCP client are already
// up by then, which is the state a static address needs - the client has to be
// stopped before the address sticks, and the call fails on a netif that is
// still down. Nothing else restarts DHCP afterwards, so the lease never lands.

#define NETCFG_IP   "net_ip"
#define NETCFG_MASK "net_mask"
#define NETCFG_GW   "net_gw"
#define NETCFG_DNS  "net_dns"

static void copy_str(char *dst, size_t cap, const char *src) {
    size_t n = src ? strlen(src) : 0;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = '\0';
}

void wifi_mgr_netcfg(wifi_mgr_netcfg_t *out) {
    memset(out, 0, sizeof(*out));
    if (config_get_str(NETCFG_IP, out->ip, sizeof(out->ip))) {
        config_get_str(NETCFG_MASK, out->mask, sizeof(out->mask));
        config_get_str(NETCFG_GW, out->gw, sizeof(out->gw));
        config_get_str(NETCFG_DNS, out->dns, sizeof(out->dns));
        if (!out->mask[0]) copy_str(out->mask, sizeof(out->mask), "255.255.255.0");
        out->from_nvs = true;
        return;
    }
    copy_str(out->ip, sizeof(out->ip), CONFIG_HOMEHUB_STATIC_IP);
    copy_str(out->mask, sizeof(out->mask), CONFIG_HOMEHUB_STATIC_NETMASK);
    copy_str(out->gw, sizeof(out->gw), CONFIG_HOMEHUB_STATIC_GATEWAY);
    copy_str(out->dns, sizeof(out->dns), CONFIG_HOMEHUB_STATIC_DNS);
}

// The STA_START event handler runs on the event loop task; reading the config
// there means four synchronous NVS reads in the middle of every (re)start,
// stalling every other Wi-Fi/IP event while NVS is busy. Read once at init and
// after each save/clear instead; the handler only consumes the snapshot.
static wifi_mgr_netcfg_t s_netcfg_cache;
static bool s_netcfg_ready = false;

static void netcfg_cache_reload(void) {
    wifi_mgr_netcfg(&s_netcfg_cache);
    s_netcfg_ready = true;
}

static bool ip4_ok(const char *s) {
    esp_ip4_addr_t a;
    return s && s[0] && esp_netif_str_to_ip4(s, &a) == ESP_OK;
}

bool wifi_mgr_netcfg_save(const char *ip, const char *mask, const char *gw, const char *dns) {
    if (!ip4_ok(ip) || !ip4_ok(mask) || !ip4_ok(gw)) return false;
    if (dns && dns[0] && !ip4_ok(dns)) return false;
    if (!config_set_str(NETCFG_IP, ip) || !config_set_str(NETCFG_MASK, mask)
        || !config_set_str(NETCFG_GW, gw)) {
        return false;
    }
    bool ok = dns && dns[0] ? config_set_str(NETCFG_DNS, dns) : config_erase_key(NETCFG_DNS);
    if (ok) netcfg_cache_reload();
    return ok;
}

bool wifi_mgr_netcfg_clear(void) {
    config_erase_key(NETCFG_IP);
    config_erase_key(NETCFG_MASK);
    config_erase_key(NETCFG_GW);
    config_erase_key(NETCFG_DNS);
    bool ok = config_key_lookup(NETCFG_IP) == CONFIG_KEY_NOT_FOUND;
    if (ok) netcfg_cache_reload();
    return ok;
}

/* A pinned address belongs to the network it was picked for. Taken out of the
 * house, the gadget has to take a DHCP lease or it never gets an address. The
 * build's SSID override names that network; no override keeps the old
 * behaviour and pins everywhere. */
static bool static_ip_applies(const char *ssid) {
    if (!CONFIG_HOMEHUB_STATIC_IP[0]) return false;
    if (!CONFIG_HOMEHUB_WIFI_SSID[0]) return true;
    return ssid && ssid[0] && strcmp(ssid, CONFIG_HOMEHUB_WIFI_SSID) == 0;
}

/* The network the boot flow joins: the build override first, else the one Link
 * saved from provisioning. */
static const char *boot_ssid(void) {
    static char saved[33];
    if (CONFIG_HOMEHUB_WIFI_SSID[0]) return CONFIG_HOMEHUB_WIFI_SSID;
    saved[0] = '\0';
    config_get_str("ssid", saved, sizeof(saved));
    return saved;
}

/* Hand the netif back to DHCP after a pinned address was applied. */
static void revert_to_dhcp(void) {
    esp_netif_ip_info_t zero = { 0 };
    esp_netif_dhcpc_stop(s_sta_netif);
    esp_netif_set_ip_info(s_sta_netif, &zero);
    esp_netif_dhcpc_start(s_sta_netif);
    ESP_LOGW(TAG, "static IP dropped: joining a network it was not picked for");
}

static void apply_static_ip(void) {
    if (!s_netcfg_ready) netcfg_cache_reload();   // only if STA_START beats init
    const wifi_mgr_netcfg_t *cfg = &s_netcfg_cache;
    if (!cfg->ip[0]) {
        return;    // DHCP, the usual case
    }
    if (!static_ip_applies(boot_ssid())) {
        ESP_LOGI(TAG, "static IP %s skipped: not the network it was picked for", cfg->ip);
        return;
    }
    esp_netif_ip_info_t ip = { 0 };
    if (esp_netif_str_to_ip4(cfg->ip, &ip.ip) != ESP_OK
        || esp_netif_str_to_ip4(cfg->mask, &ip.netmask) != ESP_OK
        || esp_netif_str_to_ip4(cfg->gw, &ip.gw) != ESP_OK) {
        ESP_LOGE(TAG, "static IP %s/%s gw %s is not parseable; staying on DHCP",
                 cfg->ip, cfg->mask, cfg->gw);
        return;
    }
    esp_err_t err = esp_netif_dhcpc_stop(s_sta_netif);
    if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        ESP_LOGW(TAG, "stopping DHCP client: %s", esp_err_to_name(err));
    }
    err = esp_netif_set_ip_info(s_sta_netif, &ip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "setting static IP failed (%s); back to DHCP",
                 esp_err_to_name(err));
        esp_netif_dhcpc_start(s_sta_netif);
        return;
    }
    /* Stopping the DHCP client also stops it handing DNS down, and a cold
     * boot has no prior lease to inherit from: with no DNS configured the
     * resolver main stays 0.0.0.0 and every name lookup fails with nothing
     * to heal it. Fall back to the gateway, the usual shape of a small LAN. */
    const char *dns_str = cfg->dns[0] ? cfg->dns : cfg->gw;
    if (dns_str[0]) {
        esp_netif_dns_info_t dns = { 0 };
        dns.ip.type = ESP_IPADDR_TYPE_V4;
        if (esp_netif_str_to_ip4(dns_str, &dns.ip.u_addr.ip4) == ESP_OK) {
            esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &dns);
        } else {
            ESP_LOGW(TAG, "static DNS %s is not parseable; left unset", dns_str);
        }
    }
    ESP_LOGI(TAG, "static IP " IPSTR " mask " IPSTR " gw " IPSTR " dns %s (%s)",
             IP2STR(&ip.ip), IP2STR(&ip.netmask), IP2STR(&ip.gw),
             dns_str[0] ? dns_str : "(none)",
             cfg->from_nvs ? "NVS" : "build config");
}

static void event_handler(void *arg, esp_event_base_t base,
                          int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        // Don't auto-connect - wait for explicit wifi_mgr_connect() call.
        // The default glue handler for this event ran first and started the
        // netif, which is what apply_static_ip() needs.
        apply_static_ip();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *ev =
            (const wifi_event_sta_disconnected_t *)data;
        ESP_LOGW(TAG, "station disconnected reason=%u rssi=%d",
                 ev ? ev->reason : 0, ev ? ev->rssi : 0);

        if (s_has_ip) {
            s_has_ip = false;
            s_ip_lost_us = esp_timer_get_time();
            link_events_record(LINK_EVENT_WIFI_DOWN, "esp-idf reason=%u rssi=%d",
                               ev ? ev->reason : 0u, ev ? ev->rssi : 0);
        }

        xEventGroupClearBits(s_events, BIT_CONNECTED | BIT_GOT_IP);
        atomic_store(&s_sta_idle, true);
        /* drop_rssi_floor() does run driver calls here, but only for the rare
         * NO_AP_FOUND-after-fast-scan case (every other reason returns before
         * touching the driver), and the association is already down at
         * DISCONNECTED, so set_config cannot hit ESP_ERR_WIFI_STATE. Moving it
         * out would thread the retry through a timer for no measurable gain. */
        bool floor_dropped = ev && drop_rssi_floor(ev->reason);
        if (s_connecting) {
            // Initial connect: retry up to MAX_INITIAL_RETRY, then fail.
            // Dropping the RSSI floor starts a fresh scan, not a retry.
            if (floor_dropped) {
                atomic_store(&s_sta_idle, false);
                esp_wifi_connect();
            } else if (s_retry < MAX_INITIAL_RETRY) {
                s_retry++;
                ESP_LOGI(TAG, "retry connect (%d/%d)", s_retry, MAX_INITIAL_RETRY);
                atomic_store(&s_sta_idle, false);
                esp_wifi_connect();
            } else {
                xEventGroupSetBits(s_events, BIT_FAIL);
            }
        } else if (s_keep_connected) {
            // Post-association drop. Reconnect forever with exponential backoff.
            ESP_LOGW(TAG, "wifi disconnected post-association, scheduling reconnect");
            if (ev) unpin_bssid(ev->reason);
            schedule_reconnect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got IP " IPSTR, IP2STR(&ev->ip_info.ip));
        if (!s_has_ip) {
            s_has_ip = true;
            if (s_ip_lost_us) {
                link_events_record(LINK_EVENT_WIFI_UP, "got IP after %llus without Wi-Fi",
                                   (unsigned long long)((esp_timer_get_time() - s_ip_lost_us) / 1000000));
            } else {
                link_events_record(LINK_EVENT_WIFI_UP, "got IP");
            }
        }
        s_retry = 0;
        s_keep_connected = true;
        s_reconnect_backoff_ms = RECONNECT_BACKOFF_MIN_MS;  // reset on success
        xEventGroupSetBits(s_events, BIT_CONNECTED | BIT_GOT_IP);
    }
}

void wifi_mgr_init(void) {
    if (s_inited) return;
    s_events = xEventGroupCreate();
    s_scan_mutex = xSemaphoreCreateMutex();
    s_cache_mutex = xSemaphoreCreateMutex();
    s_hint_mutex = xSemaphoreCreateMutex();
    // Before esp_wifi_start(): the STA_START handler consumes this snapshot,
    // and it must not fall back to synchronous NVS reads on the event task.
    netcfg_cache_reload();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    wifi_country_t country = {
        .cc = "US", .schan = 1, .nchan = 13,
        .policy = WIFI_COUNTRY_POLICY_MANUAL,
    };
    ESP_ERROR_CHECK(esp_wifi_set_country(&country));
    ESP_ERROR_CHECK(esp_wifi_start());
#if SOC_WIFI_SUPPORT_5G
    ESP_ERROR_CHECK(esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO));
#endif
#ifdef CONFIG_HOMEHUB_WIFI_MIN_MODEM
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));
#else
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
#endif
    s_inited = true;

    uint8_t mac[6] = {0};
    if (esp_wifi_get_mac(WIFI_IF_STA, mac) == ESP_OK) {
        ESP_LOGI(TAG, "WIFI STA MAC: %02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        ESP_LOGW(TAG, "esp_wifi_get_mac failed");
    }
}

bool wifi_mgr_connect(const char *ssid, const char *password, int timeout_ms) {
    if (!s_inited) wifi_mgr_init();

    TickType_t started = xTaskGetTickCount();
    TickType_t timeout_ticks = pdMS_TO_TICKS(timeout_ms);
    bool connected = false;

    // Connect owns the radio. If an optional refresh scan is active, abort it
    // and wait for the scan task to release the shared operation mutex.
    s_connecting = false;
    s_keep_connected = false;
    if (s_reconnect_timer) xTimerStop(s_reconnect_timer, 0);
    atomic_store_explicit(&s_connect_pending, true, memory_order_release);
    bool scan_cancelled = false;
    while (xSemaphoreTake(s_scan_mutex, 0) != pdTRUE) {
        esp_err_t stop_err = esp_wifi_scan_stop();
        if (stop_err == ESP_OK && !scan_cancelled) {
            ESP_LOGI(TAG, "cancelled background scan for wifi connect");
            scan_cancelled = true;
        }
        if (xTaskGetTickCount() - started >= timeout_ticks) {
            ESP_LOGW(TAG, "wifi connect timed out waiting for radio");
            atomic_store_explicit(&s_connect_pending, false,
                                  memory_order_release);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    wifi_config_t wc = {0};
    // A static address from the home LAN must not follow the gadget onto
    // another network: joining one it was not picked for means DHCP.
    if (!s_netcfg_ready) netcfg_cache_reload();
    if (s_netcfg_cache.ip[0] && !static_ip_applies(ssid)) {
        revert_to_dhcp();
    }
    // The driver reads these arrays without a terminator, so a 32-byte SSID
    // (the 802.11 maximum, which wifi_known and the scan picker accept) or a
    // 64-char PSK fills the whole field. wc is zeroed, so shorter values stay
    // NUL-padded.
    memcpy(wc.sta.ssid, ssid, strnlen(ssid, sizeof(wc.sta.ssid)));
    if (password) {
        memcpy(wc.sta.password, password,
               strnlen(password, sizeof(wc.sta.password)));
    }
    wc.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
#if CONFIG_MUSE_ENABLED
    // Beacons between wakes in max modem sleep (Muse asleep on battery):
    // about 1 s at the usual 102.4 ms interval, a third of the wakes of the
    // default 3. Min modem sleep (awake between turns) wakes every DTIM.
    wc.sta.listen_interval = 10;
#endif

    // If we have a cached BSSID for this SSID from a recent scan, target it
    // directly with WIFI_FAST_SCAN. This skips the ~10s all-channel re-scan
    // the driver does with WIFI_ALL_CHANNEL_SCAN + WIFI_CONNECT_AP_BY_SIGNAL.
    // Fall back to the full scan when no cache is available (e.g. reconnect
    // after the AP changed channels). The cache is also written by background
    // scan refreshes, so read it under s_hint_mutex.
    bool have_bssid = false;
    xSemaphoreTake(s_hint_mutex, portMAX_DELAY);
    for (int i = 0; i < s_bssid_cache_count; i++) {
        if (strcmp(s_bssid_cache[i].ssid, ssid) == 0) {
            memcpy(wc.sta.bssid, s_bssid_cache[i].bssid, 6);
            wc.sta.bssid_set = true;
            wc.sta.channel = s_bssid_cache[i].channel;
            have_bssid = true;
            ESP_LOGI(TAG, "using cached BSSID %02x:%02x:%02x:%02x:%02x:%02x ch%d (rssi %d)",
                     wc.sta.bssid[0], wc.sta.bssid[1], wc.sta.bssid[2],
                     wc.sta.bssid[3], wc.sta.bssid[4], wc.sta.bssid[5],
                     wc.sta.channel, s_bssid_cache[i].rssi);
            break;
        }
    }

    bool have_channel_hint = !have_bssid && s_channel_hint.channel != 0
                             && strcmp(s_channel_hint.ssid, ssid) == 0;
    if (have_channel_hint) {
        wc.sta.channel = s_channel_hint.channel;
#if CONFIG_MUSE_ENABLED
        wc.sta.threshold.rssi = FAST_SCAN_MIN_RSSI;
#endif
        ESP_LOGI(TAG, "starting fast scan on saved channel %u",
                 wc.sta.channel);
    }
    xSemaphoreGive(s_hint_mutex);

    if (have_bssid || have_channel_hint) {
        wc.sta.scan_method = WIFI_FAST_SCAN;
    } else {
        // No cached BSSID — full scan to find the best AP.
        wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
        wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    }

    // Let a join in progress (or a connection) wind down first; with none,
    // that would only cost half a second of every rejoin.
    if (!atomic_load(&s_sta_idle)) {
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    s_retry = 0;
    s_connecting = true;
    portENTER_CRITICAL(&s_join_lock);
    strlcpy(s_join_ssid, ssid, sizeof(s_join_ssid));
    portEXIT_CRITICAL(&s_join_lock);
    s_reconnect_backoff_ms = RECONNECT_BACKOFF_MIN_MS;
    xEventGroupClearBits(s_events, BIT_CONNECTED | BIT_FAIL | BIT_GOT_IP);

    // esp_wifi_set_config returns ESP_ERR_WIFI_STATE while the STA is still
    // tearing down a prior association; poll briefly instead of failing the
    // connect (which would surface as a misleading wifi_failed).
    esp_err_t err = ESP_OK;
    for (int i = 0; i < 30; i++) {  // ~1.5s budget @ 50ms
        err = esp_wifi_set_config(WIFI_IF_STA, &wc);
        if (err != ESP_ERR_WIFI_STATE) break;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi set_config failed: %s", esp_err_to_name(err));
        goto done;
    }
    atomic_store(&s_sta_idle, false);
    err = esp_wifi_connect();
    if (err != ESP_OK) {
        /* The connection never started, so no DISCONNECTED event will come to
         * clear this: leaving it false makes every wifi_mgr_scan() entrance
         * wait its full 1 s and every rejoin pay the disconnect dance. */
        atomic_store(&s_sta_idle, true);
        ESP_LOGE(TAG, "wifi connect start failed: %s", esp_err_to_name(err));
        goto done;
    }

    TickType_t elapsed = xTaskGetTickCount() - started;
    TickType_t remaining = elapsed < timeout_ticks
                           ? timeout_ticks - elapsed : 0;
    EventBits_t bits = xEventGroupWaitBits(
        s_events, BIT_GOT_IP | BIT_FAIL,
        pdFALSE, pdFALSE, remaining);
    connected = (bits & BIT_GOT_IP) != 0;
    if (!connected) {
        // 1.5b: any failed or timed-out attempt invalidates both shortcuts,
        // not just a failed attempt with a cached BSSID. A timed-out join
        // chasing a stale channel hint used to repeat the same fast scan
        // forever; the next attempt does a full scan (AP may have changed
        // channel or gone away).
        xSemaphoreTake(s_hint_mutex, portMAX_DELAY);
        s_bssid_cache_count = 0;
        memset(&s_channel_hint, 0, sizeof(s_channel_hint));
        xSemaphoreGive(s_hint_mutex);
    }

done:
    s_connecting = false;          // initial-attempt window is over
    portENTER_CRITICAL(&s_join_lock);
    s_join_ssid[0] = '\0';
    portEXIT_CRITICAL(&s_join_lock);
    atomic_store_explicit(&s_connect_pending, false,
                          memory_order_release);
    xSemaphoreGive(s_scan_mutex);
    return connected;
}

bool wifi_mgr_seed_channel_hint(const char *ssid, uint8_t channel) {
    if (!ssid || !channel_hint_valid(channel)) return false;
    size_t ssid_len = strnlen(ssid, sizeof(s_channel_hint.ssid));
    if (ssid_len == 0 || ssid_len >= sizeof(s_channel_hint.ssid)) return false;
    if (!s_hint_mutex) return false;   // called before wifi_mgr_init()

    xSemaphoreTake(s_hint_mutex, portMAX_DELAY);
    memset(&s_channel_hint, 0, sizeof(s_channel_hint));
    memcpy(s_channel_hint.ssid, ssid, ssid_len);
    s_channel_hint.channel = channel;
    xSemaphoreGive(s_hint_mutex);
    return true;
}

bool wifi_mgr_get_connected_channel(uint8_t *channel) {
    if (!s_inited || !channel || !wifi_mgr_is_connected()) return false;

    wifi_ap_record_t ap = {0};
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK || ap.primary == 0) {
        return false;
    }
    *channel = ap.primary;
    return true;
}

void wifi_mgr_disconnect(void) {
    if (!s_inited) return;
    s_keep_connected = false;      // suppress auto-reconnect
    if (s_reconnect_timer) xTimerStop(s_reconnect_timer, 0);
    esp_wifi_disconnect();
    xEventGroupClearBits(s_events, BIT_CONNECTED | BIT_GOT_IP);
}

void wifi_mgr_restart(void)
{
    if (!s_inited) return;
    if (s_reconnect_timer) xTimerStop(s_reconnect_timer, 0);
    s_keep_connected = false;      // no auto-reconnect from the old state
    s_connecting = false;
    portENTER_CRITICAL(&s_join_lock);
    s_join_ssid[0] = '\0';
    portEXIT_CRITICAL(&s_join_lock);
    esp_wifi_disconnect();
    esp_err_t err = esp_wifi_stop();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "wifi restart: stop failed: %s", esp_err_to_name(err));
    }
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi restart: start failed: %s", esp_err_to_name(err));
    } else {
        // Back to the state wifi_mgr_init() leaves the driver in; the
        // link's power level is re-applied by its owner afterwards.
        esp_wifi_set_ps(WIFI_PS_NONE);
    }
    // A wedged join may be chasing a stale AP: drop both shortcuts so the
    // next join scans fully instead of fast-scanning a dead BSSID/channel.
    xSemaphoreTake(s_hint_mutex, portMAX_DELAY);
    s_bssid_cache_count = 0;
    memset(&s_channel_hint, 0, sizeof(s_channel_hint));
    xSemaphoreGive(s_hint_mutex);
    s_retry = 0;
    s_reconnect_backoff_ms = RECONNECT_BACKOFF_MIN_MS;
    atomic_store(&s_sta_idle, true);
    xEventGroupClearBits(s_events, BIT_CONNECTED | BIT_GOT_IP | BIT_FAIL);
    ESP_LOGI(TAG, "wifi restart: stop/start driver");
}

bool wifi_mgr_joining(char *ssid, size_t cap) {
    portENTER_CRITICAL(&s_join_lock);
    bool joining = s_join_ssid[0] != '\0';
    if (joining && ssid && cap) strlcpy(ssid, s_join_ssid, cap);
    portEXIT_CRITICAL(&s_join_lock);
    return joining;
}

bool wifi_mgr_is_connected(void) {
    if (!s_inited) return false;
    return (xEventGroupGetBits(s_events) & BIT_GOT_IP) != 0;
}

esp_netif_t *wifi_mgr_get_netif(void) {
    return s_sta_netif;
}

int wifi_mgr_scan(wifi_scan_entry_t *out, int max_entries, uint8_t channel,
                  const char *target_ssid) {
    if (!s_inited || !out || max_entries <= 0) return 0;

    // The driver refuses to scan while a join is winding down
    // (wifi_mgr_disconnect() during a reconnect attempt); give it a moment.
    for (int i = 0; i < 20 && !atomic_load(&s_sta_idle)
                    && !wifi_mgr_is_connected(); i++) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    if (xSemaphoreTake(s_scan_mutex, 0) != pdTRUE) {
        ESP_LOGI(TAG, "scan already in progress, skipping");
        return -1;
    }
    if (atomic_load_explicit(&s_connect_pending, memory_order_acquire)) {
        ESP_LOGI(TAG, "wifi connect pending, skipping scan");
        xSemaphoreGive(s_scan_mutex);
        return -1;
    }

    // A probe that names the network is answered by one that hides it too.
    wifi_scan_config_t sc = {
        .ssid = (uint8_t *)target_ssid,
        .channel = channel,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active = { .min = 0, .max = 0 },
    };
    const char *which = target_ssid ? ", one network" : "";
    if (channel) {
        ESP_LOGI(TAG, "starting wifi scan (ch=%u%s)...", channel, which);
    } else {
        wifi_country_t cc;
        esp_wifi_get_country(&cc);
        ESP_LOGI(TAG, "starting wifi scan (country=%s ch=%d-%d%s)...",
                 cc.cc, cc.schan, cc.schan + cc.nchan - 1, which);
    }
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    if (atomic_load_explicit(&s_connect_pending, memory_order_acquire)) {
        ESP_LOGI(TAG, "scan cancelled for pending wifi connect");
        esp_wifi_clear_ap_list();
        xSemaphoreGive(s_scan_mutex);
        return -1;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan_start failed: %s", esp_err_to_name(err));
        xSemaphoreGive(s_scan_mutex);
        return -1;
    }

    uint16_t total = 0;
    esp_wifi_scan_get_ap_num(&total);
    ESP_LOGI(TAG, "scan complete, %d APs found", total);
    if (total == 0) {
        xSemaphoreGive(s_scan_mutex);
        return 0;
    }
    uint16_t want = total > SCAN_MAX_RECORDS ? SCAN_MAX_RECORDS : total;

    wifi_ap_record_t *recs = calloc(want, sizeof(*recs));
    if (!recs) {
        esp_wifi_clear_ap_list();
        xSemaphoreGive(s_scan_mutex);
        return -1;
    }
    esp_wifi_scan_get_ap_records(&want, recs);

    // Collapse the per-BSSID records to one entry per SSID: a dual-band or
    // mesh network shows up once per radio. recs is sorted by RSSI desc
    // (esp_wifi_scan_get_ap_records), so the first BSSID seen for an SSID is
    // its strongest and the deduped list stays RSSI-ordered. Mark secure if
    // any BSSID is secured, and drop hidden (blank) SSIDs.
    //
    // Also populate the BSSID cache with the strongest AP per SSID so
    // wifi_mgr_connect can target it directly without re-scanning.
    int n = 0;
    for (int i = 0; i < want; i++) {
        const char *ssid = (const char *)recs[i].ssid;
        if (ssid[0] == '\0') continue;

        int found = -1;
        for (int j = 0; j < n; j++) {
            if (strcmp(out[j].ssid, ssid) == 0) { found = j; break; }
        }
        if (found >= 0) {
            if (recs[i].rssi > out[found].rssi) out[found].rssi = recs[i].rssi;
            if (out[found].auth_mode == 0) out[found].auth_mode = (uint8_t)recs[i].authmode;
            continue;
        }
        if (n >= max_entries) continue;
        strncpy(out[n].ssid, ssid, sizeof(out[n].ssid) - 1);
        out[n].ssid[sizeof(out[n].ssid) - 1] = '\0';
        out[n].rssi = recs[i].rssi;
        out[n].auth_mode = (uint8_t)recs[i].authmode;
        // Cache the strongest BSSID for this SSID (first seen = strongest,
        // since recs is RSSI-sorted). Retain entries missed by a BLE
        // coexistence refresh so Connect can still use the boot-scan target.
        // Under s_hint_mutex: wifi_mgr_connect reads and invalidates this
        // cache from other tasks.
        xSemaphoreTake(s_hint_mutex, portMAX_DELAY);
        int cached = -1;
        for (int j = 0; j < s_bssid_cache_count; j++) {
            if (strcmp(s_bssid_cache[j].ssid, ssid) == 0) {
                cached = j;
                break;
            }
        }
        if (cached < 0 && s_bssid_cache_count < MAX_CACHED_SCANS) {
            cached = s_bssid_cache_count++;
        }
        if (cached >= 0) {
            bssid_cache_entry_t *entry = &s_bssid_cache[cached];
            strncpy(entry->ssid, ssid, sizeof(entry->ssid) - 1);
            entry->ssid[sizeof(entry->ssid) - 1] = '\0';
            memcpy(entry->bssid, recs[i].bssid, sizeof(entry->bssid));
            entry->rssi = recs[i].rssi;
            entry->channel = recs[i].primary;
        }
        xSemaphoreGive(s_hint_mutex);
        n++;
    }
    free(recs);
    xSemaphoreGive(s_scan_mutex);

    ESP_LOGI(TAG, "scan: %d records -> %d unique SSIDs", (int)want, n);
    return n;
}

int wifi_mgr_scan_and_cache(void) {
    wifi_scan_entry_t fresh[MAX_CACHED_SCANS];
    int n = wifi_mgr_scan(fresh, MAX_CACHED_SCANS, 0, NULL);
    if (n <= 0) return 0;

    xSemaphoreTake(s_cache_mutex, portMAX_DELAY);
    memcpy(s_cache, fresh, sizeof(*fresh) * n);
    s_cache_count = n;
    xSemaphoreGive(s_cache_mutex);
    ESP_LOGI(TAG, "cached %d networks", n);
    return n;
}

bool wifi_mgr_cached_scan_has(const char *ssid) {
    if (!ssid || !ssid[0] || !s_cache_mutex) return false;
    bool found = false;
    xSemaphoreTake(s_cache_mutex, portMAX_DELAY);
    for (int i = 0; i < s_cache_count && !found; i++) {
        found = strcmp(s_cache[i].ssid, ssid) == 0;
    }
    xSemaphoreGive(s_cache_mutex);
    return found;
}

int wifi_mgr_get_cached_scan(wifi_scan_entry_t *out, int max_entries) {
    if (!out || max_entries <= 0) return 0;
    xSemaphoreTake(s_cache_mutex, portMAX_DELAY);
    int n = s_cache_count > max_entries ? max_entries : s_cache_count;
    memcpy(out, s_cache, sizeof(*out) * n);
    xSemaphoreGive(s_cache_mutex);
    return n;
}

// Scan and merge into the cache. Existing entries with the same SSID are
// updated to the better RSSI (less negative); new SSIDs are appended.
// We don't drop cached entries that aren't in the fresh scan — under BLE
// coexistence the receiver can miss APs that were detected during the
// clean boot scan, and we don't want to forget them.
// Returns the new total cache count, or 0 when no fresh scan completed.
int wifi_mgr_scan_and_merge_cache(void) {
    wifi_scan_entry_t fresh[MAX_CACHED_SCANS];
    int n = wifi_mgr_scan(fresh, MAX_CACHED_SCANS, 0, NULL);
    if (n <= 0) return 0;

    xSemaphoreTake(s_cache_mutex, portMAX_DELAY);
    for (int i = 0; i < n; i++) {
        bool merged = false;
        for (int j = 0; j < s_cache_count; j++) {
            if (strcmp(fresh[i].ssid, s_cache[j].ssid) == 0) {
                if (fresh[i].rssi > s_cache[j].rssi) {
                    s_cache[j].rssi = fresh[i].rssi;
                    s_cache[j].auth_mode = fresh[i].auth_mode;
                }
                merged = true;
                break;
            }
        }
        if (!merged && s_cache_count < MAX_CACHED_SCANS) {
            s_cache[s_cache_count++] = fresh[i];
        }
    }
    int total = s_cache_count;
    xSemaphoreGive(s_cache_mutex);
    ESP_LOGI(TAG, "merged scan: %d fresh, %d cached total", n, total);
    return total;
}
