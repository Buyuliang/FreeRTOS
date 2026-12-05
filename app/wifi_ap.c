#include "wifi_ap.h"

#include "FreeRTOS.h"
#include "board.h"
#include "esp32s3_wifi_phy.h"
#include "esp32s3_wifi_rx.h"
#include "esp32s3_wifi_tx.h"
#include "task.h"
#include "uart0.h"
#include "wifi_ap_ipv4.h"
#include "wifi_ccmp.h"
#include "wifi_sha1.h"
#include "wifi_wpa2.h"
#include "wifi_wpa2_ap.h"
#if defined(WIFI_AP_STA_LINK)
#include "wifi_station.h"
#endif

#define STRINGIFY_VALUE(value) #value
#define STRINGIFY(value) STRINGIFY_VALUE(value)
_Static_assert(WIFI_AP_CHANNEL >= 1 && WIFI_AP_CHANNEL <= 13, "invalid 2.4 GHz Wi-Fi channel");
enum { CHANNEL = WIFI_AP_CHANNEL, MAC_HEADER = 24, STACK_WORDS = 1024, CAPABILITY = 0x0431 };
enum { BEACON_INTERVAL_TU = 50 };
enum { BEACON_INTERVAL_US = BEACON_INTERVAL_TU * 1024 };
enum { STATION_AID = 1 };
enum { DATA_FRAME_BYTES = MAC_HEADER + 8 + WIFI_AP_IPV4_PACKET + WIFI_CCMP_OVERHEAD };
enum { RETRY_SPACING_MS = 1 };
#if defined(WIFI_AP_STA_LINK)
enum { PS_QUEUE_SIZE = 24, DEFERRED_RETRIES = 3 };
#else
enum { PS_QUEUE_SIZE = 8, DEFERRED_RETRIES = 1 };
#endif
enum { QUEUE_HIGH_WATER = 4, RETRY_MAX_AGE_MS = 18 };
enum peer_state { NO_PEER, AUTHENTICATED, ASSOCIATING, EXCHANGING_KEYS, AUTHORIZED };

static const uint8_t ssid[] = "ESP32-Xtensa-AP";
static const uint8_t broadcast[] = {255, 255, 255, 255, 255, 255};
static const uint8_t llc_prefix[] = {0xaa, 0xaa, 3, 0, 0, 0};
enum { SUPPORTED_RATES_IE_BYTES = 10 };
static const uint8_t rates[] = {
    1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24,
    50, 4, 0x30, 0x48, 0x60, 0x6c,
};
struct buffered_frame {
    unsigned size;
    unsigned retries;
    TickType_t ready_at;
#if defined(WIFI_AP_STA_LINK)
    TickType_t queued_at;
    bool buffered_for_power_save;
#endif
    uint8_t data[DATA_FRAME_BYTES];
};

static struct {
    uint8_t address[6];
    uint8_t peer[6];
    uint8_t pmk[32];
    uint8_t seed[32];
    uint8_t gtk[16];
    struct wifi_wpa2_ap exchange;
    struct wifi_ccmp_key tx_rx_key;
    enum peer_state state;
    bool peer_dozing;
    bool power_save_poll;
    unsigned ps_head;
    unsigned ps_count;
    struct buffered_frame ps_queue[PS_QUEUE_SIZE];
    unsigned sequence;
    uint32_t session;
    TickType_t session_start;
    uint8_t outgoing[DATA_FRAME_BYTES];
    unsigned outgoing_size;
} ap;
static StackType_t stack[STACK_WORDS];
static StaticTask_t task;

#if defined(WIFI_AP_STA_LINK) && defined(WIFI_RATE_TEST)
static struct wifi_ap_queue_stats queue_stats;

void wifi_ap_reset_queue_stats(void)
{
    queue_stats = (struct wifi_ap_queue_stats){0};
    ap.tx_rx_key.replay_rejected = 0;
    ap.tx_rx_key.mic_rejected = 0;
}

const struct wifi_ap_queue_stats *wifi_ap_get_queue_stats(void)
{
    queue_stats.replay_rejected = ap.tx_rx_key.replay_rejected;
    queue_stats.mic_rejected = ap.tx_rx_key.mic_rejected;
    queue_stats.pending = ap.ps_count;
    return &queue_stats;
}
#endif

static void copy(uint8_t *out, const uint8_t *in, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) {
        out[i] = in[i];
    }
}

static bool equal(const uint8_t *a, const uint8_t *b, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static void set_discovery_filter(bool enabled)
{
#if defined(WIFI_AP_STA_LINK)
    (void)enabled;
#else
    esp32s3_wifi_rx_set_promiscuous(enabled);
#endif
}

static void le16(uint8_t *out, unsigned value)
{
    out[0] = value;
    out[1] = value >> 8;
}

static bool provision(void)
{
    uint8_t message[84];
    unsigned size = 0;
    TickType_t start = xTaskGetTickCount();
    uart0_puts("WIFI_AP_PROVISION_READY\r\n");
    while (size < sizeof(message) && xTaskGetTickCount() - start < pdMS_TO_TICKS(15000)) {
        int byte;
        while (size < sizeof(message) && (byte = uart0_getc()) >= 0) {
            message[size++] = (uint8_t)byte;
        }
        vTaskDelay(1);
    }
    static const uint8_t magic[] = {'W', 'A', 'P', '1'};
    bool valid = size == sizeof(message) && equal(message, magic, sizeof(magic));
    if (valid) {
        copy(ap.pmk, message + 4, sizeof(ap.pmk));
        copy(ap.seed, message + 36, sizeof(ap.seed));
        copy(ap.gtk, message + 68, sizeof(ap.gtk));
    }
    volatile uint8_t *wipe = message;
    for (unsigned i = 0; i < sizeof(message); ++i) {
        wipe[i] = 0;
    }
    return valid;
}

static uint8_t *header(uint8_t *frame, unsigned type, unsigned flags, const uint8_t receiver[6])
{
    frame[0] = type;
    frame[1] = flags;
    le16(frame + 2, receiver[0] & 1u ? 0 : 314);
    copy(frame + 4, receiver, 6);
    copy(frame + 10, ap.address, 6);
    copy(frame + 16, ap.address, 6);
    le16(frame + 22, (++ap.sequence & 0xfffu) << 4);
    return frame + MAC_HEADER;
}

static unsigned advertisement(uint8_t *frame, unsigned type, const uint8_t receiver[6])
{
    uint8_t *body = header(frame, type, 0, receiver);
    uint64_t timestamp = board_time_us();
    for (unsigned i = 0; i < 8; ++i) {
        body[i] = timestamp;
        timestamp >>= 8;
    }
    le16(body + 8, BEACON_INTERVAL_TU);
    le16(body + 10, CAPABILITY);
    unsigned size = 12;
    body[size++] = 0;
    body[size++] = sizeof(ssid) - 1;
    copy(body + size, ssid, sizeof(ssid) - 1);
    size += sizeof(ssid) - 1;
    copy(body + size, rates, SUPPORTED_RATES_IE_BYTES);
    size += SUPPORTED_RATES_IE_BYTES;
    body[size++] = 3;
    body[size++] = 1;
    body[size++] = CHANNEL;
    if (type == 0x80) {
        uint8_t tim[] = {5, 4, 0, 1, 0, ap.ps_count ? 1u << STATION_AID : 0};
        copy(body + size, tim, sizeof(tim));
        size += sizeof(tim);
    }
    const uint8_t erp[] = {42, 1, 0};
    copy(body + size, erp, sizeof(erp));
    size += sizeof(erp);
    copy(body + size, rates + SUPPORTED_RATES_IE_BYTES, sizeof(rates) - SUPPORTED_RATES_IE_BYTES);
    size += sizeof(rates) - SUPPORTED_RATES_IE_BYTES;
    copy(body + size, wifi_wpa2_rsn_ie, WIFI_WPA2_RSN_BYTES);
    return MAC_HEADER + size + WIFI_WPA2_RSN_BYTES;
}

static void send_beacon_if_due(uint64_t *next_beacon)
{
    uint64_t now = board_time_us();
    if (now < *next_beacon) {
        return;
    }
    *next_beacon += BEACON_INTERVAL_US;
    if (*next_beacon <= now) {
        *next_beacon = now + BEACON_INTERVAL_US;
    }
    uint8_t frame[112];
    unsigned length = advertisement(frame, 0x80, broadcast);
    esp32s3_wifi_ap_tx(frame, length, ap.address);
}

static bool request_elements(const uint8_t *data, unsigned size, unsigned *ofdm_rates)
{
    bool probe = ofdm_rates == 0;
    bool named = false;
    bool rsn = false;
    for (unsigned offset = 0; offset < size;) {
        if (size - offset < 2) {
            return false;
        }
        unsigned type = data[offset++];
        unsigned length = data[offset++];
        if (length > size - offset) {
            return false;
        }
        if (type == 0) {
            named = (probe && length == 0) ||
                    (length == sizeof(ssid) - 1 && equal(data + offset, ssid, length));
        } else if (ofdm_rates && (type == 1 || type == 50)) {
            for (unsigned i = 0; i < length; ++i) {
                unsigned rate = data[offset + i] & 0x7fu;
                if (rate == 12u) {
                    *ofdm_rates |= WIFI_AP_OFDM_6M;
                } else if (rate == 24u) {
                    *ofdm_rates |= WIFI_AP_OFDM_12M;
                }
            }
        } else if (type == 48 && length >= 18) {
            /* The offered group, pairwise, and AKM selectors are CCMP and PSK. */
            rsn = equal(data + offset, wifi_wpa2_rsn_ie + 2, 18);
        }
        offset += length;
    }
    return named && (probe || rsn);
}

static void auth_reply(const uint8_t peer[6])
{
    uint8_t *body = header(ap.outgoing, 0xb0, 0, peer);
    le16(body, 0);
    le16(body + 2, 2);
    le16(body + 4, 0);
    ap.outgoing_size = MAC_HEADER + 6;
}

static void assoc_reply(void)
{
    uint8_t *body = header(ap.outgoing, 0x10, 0, ap.peer);
    le16(body, CAPABILITY);
    le16(body + 2, 0);
    le16(body + 4, 0xc000u | STATION_AID);
    copy(body + 6, rates, sizeof(rates));
    ap.outgoing_size = MAC_HEADER + 6 + sizeof(rates);
}

static void start_keys(void)
{
    ++ap.session;
    uint8_t context[5];
    for (unsigned i = 0; i < 4; ++i) {
        context[i] = (uint8_t)(ap.session >> (i * 8));
    }
    uint8_t nonce[32];
    uint8_t hash[20];
    for (unsigned i = 0; i < 2; ++i) {
        context[4] = i;
        wifi_hmac_sha1(ap.seed, sizeof(ap.seed), context, sizeof(context), hash);
        copy(nonce + 16 * i, hash, 16);
    }
    wifi_wpa2_ap_start(&ap.exchange, ap.pmk, ap.gtk, nonce, ap.peer, ap.address, ap.session * 2);
    ap.state = EXCHANGING_KEYS;
}

static void send_key_message(void)
{
    uint8_t wire[MAC_HEADER + 8 + 155];
    uint8_t *body = header(wire, 0x08, 2, ap.peer);
    copy(body, llc_prefix, sizeof(llc_prefix));
    body[6] = 0x88;
    body[7] = 0x8e;
    unsigned key_bytes = wifi_wpa2_ap_output(&ap.exchange, body + 8);
    if (key_bytes) {
        esp32s3_wifi_ap_tx(wire, MAC_HEADER + 8 + key_bytes, ap.address);
    }
}

static struct buffered_frame *buffer_frame(unsigned length)
{
#if defined(WIFI_AP_STA_LINK) && defined(WIFI_RATE_TEST)
    if (length && ap.ps_count == PS_QUEUE_SIZE) {
        ++queue_stats.full;
    }
#endif
    if (!length || ap.ps_count == PS_QUEUE_SIZE) {
        return 0;
    }
    unsigned tail = (ap.ps_head + ap.ps_count) % PS_QUEUE_SIZE;
    struct buffered_frame *packet = &ap.ps_queue[tail];
    packet->size = length;
    packet->ready_at = xTaskGetTickCount();
    packet->retries = 0;
    copy(packet->data, ap.outgoing, length);
    ++ap.ps_count;
#if defined(WIFI_AP_STA_LINK)
    packet->queued_at = packet->ready_at;
    packet->buffered_for_power_save = ap.peer_dozing;
#endif
#if defined(WIFI_AP_STA_LINK) && defined(WIFI_RATE_TEST)
    ++queue_stats.buffered;
    queue_stats.while_dozing += ap.peer_dozing;
    if (ap.ps_count > queue_stats.peak) {
        queue_stats.peak = ap.ps_count;
    }
#endif
    return packet;
}

static void defer_retry(struct buffered_frame *packet, TickType_t now)
{
#if defined(WIFI_AP_STA_LINK) && defined(WIFI_RATE_TEST)
    ++queue_stats.deferred;
#endif
    packet->data[1] |= 0x08u;
    packet->ready_at = now + pdMS_TO_TICKS(RETRY_SPACING_MS);
    ++packet->retries;
}

static void send_buffered(TickType_t now)
{
    bool delivered;
#if defined(WIFI_AP_STA_LINK)
    bool retry_after_backoff = false;
    bool completed = esp32s3_wifi_ap_data_busy();
    if (completed) {
        enum wifi_tx_result result = esp32s3_wifi_ap_data_poll();
        if (result == WIFI_TX_PENDING || ap.state != AUTHORIZED || !ap.ps_count) {
            return;
        }
        delivered = result == WIFI_TX_OK;
        retry_after_backoff = result == WIFI_TX_UNCONFIRMED;
    }
    if (!completed && (!ap.ps_count || (ap.peer_dozing && !ap.power_save_poll))) {
        return;
    }
#else
    if (!ap.ps_count || (ap.peer_dozing && !ap.power_save_poll)) {
        return;
    }
    const bool completed = false;
#endif
    struct buffered_frame *packet = &ap.ps_queue[ap.ps_head];
    if (!completed) {
        if (!ap.power_save_poll && (int32_t)(now - packet->ready_at) < 0) {
            return;
        }
#if defined(WIFI_AP_STA_LINK)
        if (packet->buffered_for_power_save) {
            packet->queued_at = now;
            packet->buffered_for_power_save = false;
        }
        bool fallback = packet->retries > DEFERRED_RETRIES;
        bool extra_allowed = ap.ps_count == 1 &&
                             now - packet->queued_at < pdMS_TO_TICKS(RETRY_MAX_AGE_MS);
        bool queue_ofdm = !fallback &&
                          esp32s3_wifi_ap_data_supported(packet->data, packet->size);
#endif
        ap.power_save_poll = false;
        /* More Data and Retry are masked out of the CCMP additional data. */
        packet->data[1] &= ~0x20u;
        if (ap.ps_count > 1) {
            packet->data[1] |= 0x20u;
        }
#if defined(WIFI_AP_STA_LINK)
        if (queue_ofdm && esp32s3_wifi_ap_data_start(packet->data, packet->size, ap.address)) {
            return;
        }
        if (!fallback) {
            delivered = esp32s3_wifi_ap_tx(packet->data, packet->size, ap.address);
        } else if (extra_allowed) {
            delivered = packet->size >= 256
                            ? esp32s3_wifi_ap_data_retry(packet->data, packet->size, ap.address)
                            : esp32s3_wifi_ap_tx(packet->data, packet->size, ap.address);
        } else {
            delivered = false;
        }
#else
        delivered = esp32s3_wifi_ap_tx(packet->data, packet->size, ap.address);
#endif
    }
    TickType_t finished = xTaskGetTickCount();
    bool can_retry = packet->retries < DEFERRED_RETRIES;
#if defined(WIFI_AP_STA_LINK)
    /* Keep retries in CCMP packet-number order without holding an older head indefinitely. */
    can_retry |= packet->retries == DEFERRED_RETRIES && ap.ps_count == 1 && !ap.peer_dozing;
    can_retry &= finished - packet->queued_at < pdMS_TO_TICKS(RETRY_MAX_AGE_MS);
#endif
    if (!delivered && can_retry) {
        defer_retry(packet, finished);
#if defined(WIFI_AP_STA_LINK)
        if (retry_after_backoff) {
            packet->ready_at = finished;
        }
#endif
        return;
    }
#if defined(WIFI_AP_STA_LINK) && defined(WIFI_RATE_TEST)
    unsigned age_ms = pdTICKS_TO_MS(finished - packet->queued_at);
    queue_stats.extra_recovered += delivered && packet->retries > DEFERRED_RETRIES;
    queue_stats.retry_drops += !delivered;
    queue_stats.mac_confirmed += delivered;
    if (age_ms > queue_stats.max_age_ms) {
        queue_stats.max_age_ms = age_ms;
    }
#endif
    ap.ps_head = (ap.ps_head + 1) % PS_QUEUE_SIZE;
    --ap.ps_count;
}

static void receive_data(const uint8_t *frame, unsigned size)
{
    if ((frame[1] & 0x43u) == 0x41 && ap.state == AUTHORIZED) {
#if defined(WIFI_AP_STA_LINK) && defined(WIFI_RATE_TEST)
        ++queue_stats.protected_rx;
#endif
        static uint8_t payload[1536];
        unsigned bytes = wifi_ccmp_decrypt(&ap.tx_rx_key, frame, size, payload, sizeof(payload));
        if (bytes < 8 || !equal(payload, llc_prefix, sizeof(llc_prefix))) {
#if defined(WIFI_AP_STA_LINK) && defined(WIFI_RATE_TEST)
            ++queue_stats.rejected_rx;
#endif
            return;
        }
        unsigned protocol = ((unsigned)payload[6] << 8) | payload[7];
        uint8_t *out = header(ap.outgoing, 0x08, 2, ap.peer);
        copy(out, llc_prefix, sizeof(llc_prefix));
        out[6] = payload[6];
        out[7] = payload[7];
        unsigned reply = wifi_ap_ipv4_reply(protocol, payload + 8, bytes - 8, ap.address,
                                             ap.peer, out + 8);
        if (reply) {
#if defined(WIFI_AP_STA_LINK) && defined(WIFI_RATE_TEST)
            queue_stats.icmp_prepared += protocol == 0x0800u && out[8 + 9] == 1;
#endif
            unsigned length = wifi_ccmp_encrypt(&ap.tx_rx_key, ap.outgoing, MAC_HEADER,
                                                8 + reply, sizeof(ap.outgoing));
#if defined(WIFI_AP_STA_LINK)
            const bool queue = true;
#else
            bool queue = ap.peer_dozing || ap.ps_count;
#endif
            if (!queue) {
                ap.outgoing_size = length;
            } else {
                bool first = ap.ps_count == 0;
                if (buffer_frame(length) && first && ap.peer_dozing) {
                    uart0_puts("WIFI_AP_PS_BUFFERED\r\n");
                }
            }
        }
        return;
    }
    if ((frame[1] & 0x43u) != 1 || ap.state != EXCHANGING_KEYS) {
        return;
    }
    unsigned start = (frame[0] & 0x80u) ? 26u : MAC_HEADER;
    if (start == 26 && (frame[1] & 0x80u)) {
        start += 4;
    }
    if (size < start + 8 || !equal(frame + start, llc_prefix, sizeof(llc_prefix)) ||
        frame[start + 6] != 0x88 || frame[start + 7] != 0x8e) {
        return;
    }
    enum wifi_ap_key_state previous = ap.exchange.state;
    wifi_wpa2_ap_input(&ap.exchange, frame + start + 8, size - start - 8);
    if (previous == WIFI_AP_KEY_M1 && ap.exchange.state == WIFI_AP_KEY_M3) {
        uart0_puts("WIFI_AP_WPA_M2_OK\r\n");
    } else if (ap.exchange.state == WIFI_AP_KEY_READY) {
        wifi_ccmp_set_key(&ap.tx_rx_key, ap.exchange.ptk + 32, 0, 0);
        ap.state = AUTHORIZED;
        uart0_puts("WIFI_AP_STA_AUTHORIZED\r\n");
    }
}

void wifi_ap_received(const uint8_t *frame, unsigned size)
{
    if (size >= 16 && frame[0] == 0xa4 && ap.state == AUTHORIZED &&
        equal(frame + 4, ap.address, 6) && equal(frame + 10, ap.peer, 6) &&
        frame[2] == STATION_AID && frame[3] == 0xc0) {
        ap.power_save_poll = ap.ps_count != 0;
        return;
    }
    if (size < MAC_HEADER || (frame[10] & 1u)) {
        return;
    }
    if (frame[0] == 0x40 && (equal(frame + 4, ap.address, 6) || equal(frame + 4, broadcast, 6)) &&
        request_elements(frame + MAC_HEADER, size - MAC_HEADER, 0)) {
        static TickType_t last_probe;
        TickType_t now = xTaskGetTickCount();
        if (now - last_probe >= pdMS_TO_TICKS(5)) {
            last_probe = now;
            ap.outgoing_size = advertisement(ap.outgoing, 0x50, frame + 10);
        }
        return;
    }
    if (!equal(frame + 4, ap.address, 6)) {
        return;
    }
    const uint8_t *source = frame + 10;
    if (frame[0] == 0xb0 && size >= 30 && !frame[24] && !frame[25] && frame[26] == 1 &&
        !frame[27] && !frame[28] && !frame[29] &&
        (ap.state == NO_PEER || equal(ap.peer, source, 6))) {
        copy(ap.peer, source, 6);
        ap.session_start = xTaskGetTickCount();
        ap.state = AUTHENTICATED;
        ap.tx_rx_key.active = false;
        ap.peer_dozing = false;
        ap.power_save_poll = false;
        ap.ps_count = 0;
        set_discovery_filter(false);
        auth_reply(source);
        uart0_puts("WIFI_AP_STA_AUTHENTICATED\r\n");
    } else if (ap.state != NO_PEER && equal(ap.peer, source, 6)) {
        if (ap.state == AUTHORIZED && (frame[0] & 0x0cu) == 0x08 && (frame[1] & 3u) == 1u) {
            ap.peer_dozing = (frame[1] & 0x10u) != 0;
        }
        bool can_associate = ap.state == AUTHENTICATED ||
                             (ap.state == EXCHANGING_KEYS && ap.exchange.state == WIFI_AP_KEY_M1);
        if ((frame[0] == 0x00 || frame[0] == 0x20) && can_associate) {
            unsigned start = frame[0] == 0x20 ? 34 : 28;
            unsigned ofdm_rates = 0;
            if (size >= start && request_elements(frame + start, size - start, &ofdm_rates)) {
                esp32s3_wifi_ap_set_ofdm(ofdm_rates);
                assoc_reply();
                if (ap.state == AUTHENTICATED) {
                    ap.state = ASSOCIATING;
                    uart0_puts("WIFI_AP_STA_ASSOCIATED\r\n");
                }
            }
        } else if (frame[0] == 0xc0 || frame[0] == 0xa0) {
            ap.state = NO_PEER;
            ap.tx_rx_key.active = false;
            ap.ps_count = 0;
            set_discovery_filter(true);
        } else if ((frame[0] & 0x4cu) == 0x08) {
            receive_data(frame, size);
        }
    }
}

static bool start_radio(struct wifi_rx_status *rx)
{
    struct wifi_bbpll_status bbpll;
    if (esp32s3_wifi_bbpll_prepare(&bbpll) != WIFI_BBPLL_READY) {
        return false;
    }
    taskENTER_CRITICAL();
    board_use_pll();
    port_update_tick_clock();
    taskEXIT_CRITICAL();
    if (!esp32s3_wifi_rx_start(rx)) {
        return false;
    }
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        struct wifi_rfpll_status rfpll;
        if (esp32s3_wifi_rfpll_tune(CHANNEL, &rfpll) == WIFI_RFPLL_CAL_DONE &&
            esp32s3_wifi_phy_rx_enable()) {
            esp32s3_wifi_phy_use_packet_rx();
            esp32s3_wifi_rx_enable(rx);
            return true;
        }
    }
    return false;
}

static void ap_task(void *unused)
{
    (void)unused;
    esp32s3_wifi_station_address(ap.address);
#if defined(WIFI_AP_STA_LINK)
    for (unsigned i = sizeof(ap.address); i-- > 1 && ++ap.address[i] == 0;) {}
    bool station_configured = wifi_station_provision();
#else
    bool station_configured = true;
#endif
    struct wifi_rx_status radio;
    if (station_configured && provision() && start_radio(&radio)) {
#if defined(WIFI_AP_STA_LINK)
        wifi_station_configure_interface();
        esp32s3_wifi_rx_set_interface(1, ap.address, ap.address);
        wifi_station_start();
#endif
        esp32s3_wifi_packet_mode();
        uint64_t next_beacon = board_time_us();
        uart0_puts("WIFI_AP_READY channel=" STRINGIFY(WIFI_AP_CHANNEL) " ssid=ESP32-Xtensa-AP\r\n");
        TickType_t key_timer = xTaskGetTickCount();
        TickType_t key_delay = 0;
        enum wifi_ap_key_state last_key_state = WIFI_AP_KEY_IDLE;
        for (;;) {
#if defined(WIFI_AP_STA_LINK)
            bool station_busy = esp32s3_wifi_station_data_busy();
            bool ap_can_send = esp32s3_wifi_ap_tx_available();
#else
            const bool station_busy = false;
            const bool ap_can_send = true;
#endif
#if defined(WIFI_AP_STA_LINK)
            if (esp32s3_wifi_ap_data_busy()) {
                send_buffered(xTaskGetTickCount());
                ap_can_send = esp32s3_wifi_ap_tx_available();
            }
            if (ap_can_send) {
                send_beacon_if_due(&next_beacon);
            }
#endif
            if (ap_can_send && ap.state == AUTHORIZED && ap.ps_count >= QUEUE_HIGH_WATER) {
                send_buffered(xTaskGetTickCount());
            }
#if defined(WIFI_AP_STA_LINK)
            if (station_busy || esp32s3_wifi_ap_data_busy() || !ap.outgoing_size) {
                wifi_station_service();
                station_busy = esp32s3_wifi_station_data_busy();
            }
            ap_can_send = esp32s3_wifi_ap_tx_available();
#endif
            bool receive_backlog = true;
#if defined(WIFI_AP_STA_LINK)
            const unsigned receive_budget = 4;
#else
            const unsigned receive_budget = 8;
#endif
            for (unsigned i = 0; i < receive_budget; ++i) {
                struct wifi_beacon beacon;
                unsigned completed = radio.dma_completed;
                if (!ap.outgoing_size) {
                    esp32s3_wifi_rx_poll(&radio, &beacon);
                }
                if (ap.outgoing_size) {
                    if (!ap_can_send) {
                        break;
                    }
                    bool sent = esp32s3_wifi_ap_tx(ap.outgoing, ap.outgoing_size, ap.address);
#if defined(WIFI_AP_STA_LINK) && defined(WIFI_RATE_TEST)
                    queue_stats.mac_confirmed += sent && (ap.outgoing[1] & 0x40u);
#endif
                    if (!sent && ap.state == AUTHORIZED && (ap.outgoing[1] & 0x40u)) {
                        struct buffered_frame *packet = buffer_frame(ap.outgoing_size);
                        if (packet) {
                            defer_retry(packet, xTaskGetTickCount());
                        }
                    }
                    ap.outgoing_size = 0;
                    if (ap.state == ASSOCIATING) {
                        if (sent) {
                            start_keys();
                            last_key_state = WIFI_AP_KEY_M1;
                            key_timer = xTaskGetTickCount();
                            key_delay = pdMS_TO_TICKS(25);
                        } else {
                            ap.state = AUTHENTICATED;
                        }
                    }
                }
                if (ap_can_send && ap.state == AUTHORIZED && ap.power_save_poll) {
                    send_buffered(xTaskGetTickCount());
#if defined(WIFI_AP_STA_LINK)
                    ap_can_send = esp32s3_wifi_ap_tx_available();
#endif
                }
                if (completed == radio.dma_completed) {
                    receive_backlog = false;
                    break;
                }
            }
            if (!ap_can_send) {
                continue;
            }
            TickType_t now = xTaskGetTickCount();
            if (ap.state == AUTHORIZED) {
                send_buffered(now);
            }
#if defined(WIFI_AP_STA_LINK)
            if (esp32s3_wifi_ap_data_busy()) {
                continue;
            }
#endif
            if (ap.state != NO_PEER && ap.state != AUTHORIZED &&
                now - ap.session_start >= pdMS_TO_TICKS(10000)) {
                ap.state = NO_PEER;
                set_discovery_filter(true);
            }
            if (ap.state == EXCHANGING_KEYS &&
                (ap.exchange.state != last_key_state || now - key_timer >= key_delay)) {
                last_key_state = ap.exchange.state;
                key_timer = now;
                key_delay = pdMS_TO_TICKS(350);
                send_key_message();
            }
#if !defined(WIFI_AP_STA_LINK)
            send_beacon_if_due(&next_beacon);
#endif
#if defined(WIFI_AP_STA_LINK)
            bool ap_runnable = ap.state == AUTHORIZED && ap.ps_count &&
                               (!ap.peer_dozing || ap.power_save_poll) &&
                               (int32_t)(xTaskGetTickCount() - ap.ps_queue[ap.ps_head].ready_at) >= 0;
            if (!receive_backlog && !station_busy && !ap_runnable) {
                vTaskDelay(1);
            }
#else
            (void)receive_backlog;
            (void)station_busy;
            vTaskDelay(1);
#endif
        }
    }
    uart0_puts("WIFI_AP_START_FAILED\r\n");
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

void wifi_ap_create(void)
{
    TaskHandle_t handle = xTaskCreateStatic(ap_task, "wifi-ap", STACK_WORDS, 0, 1, stack, &task);
    configASSERT(handle != 0);
}
