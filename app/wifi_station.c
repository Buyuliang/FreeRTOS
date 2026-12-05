#include "wifi_station.h"

#include "FreeRTOS.h"
#include "board.h"
#include "esp32s3_wifi_phy.h"
#include "esp32s3_wifi_rx.h"
#include "esp32s3_wifi_tx.h"
#include "task.h"
#include "uart0.h"
#include "wifi_ap.h"
#include "wifi_ccmp.h"
#include "wifi_ipv4.h"
#include "wifi_wpa2.h"

enum {
    CHANNEL = 4,
    PROVISION_BYTES = 107,
    WIFI_HEADER_BYTES = 24,
    STACK_WORDS = 1024,
};

enum station_state {
    WAITING_FOR_BEACON,
    PROBING,
    AUTHENTICATING,
    ASSOCIATING,
    EXCHANGING_KEYS,
    KEY_REPLY_SENT,
    DISCONNECTED,
};

static struct {
    uint8_t address[6];
    uint8_t bssid[6];
    uint8_t ssid[32];
    uint8_t xid[4];
    unsigned ssid_size;
    unsigned sequence;
    enum station_state state;
} station;

static const uint8_t eapol_header[] = {0xaa, 0xaa, 3, 0, 0, 0, 0x88, 0x8e};
#if !defined(WIFI_AP_STA_LINK)
static StackType_t stack[STACK_WORDS];
static StaticTask_t task;
#endif
static struct wifi_ccmp_key pairwise_key;
static struct wifi_ccmp_key group_key;
static struct wifi_ipv4 ipv4;
static unsigned group_revision;
static TickType_t lease_started;
static TickType_t keys_sent_at;
static TickType_t last_m4_attempt;
static unsigned m4_retries;
static uint8_t m4_replay[8];
static uint8_t m4_sequence[2];
static bool m4_prepared;
static bool protected_received;
static struct {
    TickType_t started;
    TickType_t last_send;
    TickType_t last_network;
    enum station_state last_state;
    enum wifi_ipv4_phase last_network_phase;
    bool reported;
} station_run;

static void copy(uint8_t *dest, const uint8_t *source, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) {
        dest[i] = source[i];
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

bool wifi_station_provision(void)
{
    uint8_t input[PROVISION_BYTES];
    unsigned received = 0;
    TickType_t start = xTaskGetTickCount();
    uart0_puts("LAB_PURE_PROVISION_READY\r\n");
    while (received < sizeof(input) && xTaskGetTickCount() - start < pdMS_TO_TICKS(15000)) {
        int byte;
        while (received < sizeof(input) && (byte = uart0_getc()) >= 0) {
            input[received++] = (uint8_t)byte;
        }
        vTaskDelay(1);
    }
    static const uint8_t magic[] = {'W', 'K', 'E', 'Y'};
    bool valid = received == sizeof(input) && equal(input, magic, sizeof(magic)) &&
                 input[10] && input[10] <= sizeof(station.ssid);
    if (valid) {
        copy(station.bssid, input + 4, sizeof(station.bssid));
        station.ssid_size = input[10];
        copy(station.ssid, input + 11, station.ssid_size);
        esp32s3_wifi_station_address(station.address);
        wifi_wpa2_begin(input + 43, input + 75, station.address, station.bssid);
        copy(station.xid, input + 75, sizeof(station.xid));
    }
    volatile uint8_t *wipe = input;
    for (unsigned i = 0; i < sizeof(input); ++i) {
        wipe[i] = 0;
    }
    return valid;
}

void wifi_station_configure_interface(void)
{
    esp32s3_wifi_rx_set_interface(0, station.address, station.bssid);
}

static uint8_t *header(uint8_t *frame, unsigned type, unsigned control, unsigned duration)
{
    frame[0] = type;
    frame[1] = control;
    frame[2] = duration;
    frame[3] = duration >> 8;
    copy(frame + 4, station.bssid, sizeof(station.bssid));
    copy(frame + 10, station.address, sizeof(station.address));
    copy(frame + 16, station.bssid, sizeof(station.bssid));
    unsigned seq = ++station.sequence & 0xfffu;
    frame[22] = seq << 4;
    frame[23] = seq >> 4;
    return frame + WIFI_HEADER_BYTES;
}

static unsigned append_elements(uint8_t *out)
{
    static const uint8_t rates[] = {
        1, 4, 0x82, 0x84, 0x8b, 0x96,
#if defined(WIFI_AP_STA_LINK)
        50, 8, 0x0c, 0x12, 0x18, 0x24, 0x30, 0x48, 0x60, 0x6c,
#else
        /* Keep the negotiated downlink rate within the legacy RX profile. */
        50, 5, 0x0c, 0x12, 0x18, 0x24, 0x30,
#endif
    };
    out[0] = 0;
    out[1] = station.ssid_size;
    copy(out + 2, station.ssid, station.ssid_size);
    copy(out + 2 + station.ssid_size, rates, sizeof(rates));
    return 2 + station.ssid_size + sizeof(rates);
}

static void advance(void)
{
    uint8_t frame[160];
    uint8_t *body;
    unsigned size;
    switch (station.state) {
    case PROBING:
        body = header(frame, 0x40, 0, 0);
        size = append_elements(body);
        break;
    case AUTHENTICATING:
        body = header(frame, 0xb0, 0, 314);
        body[0] = 0;
        body[1] = 0;
        body[2] = 1;
        body[3] = 0;
        body[4] = 0;
        body[5] = 0;
        size = 6;
        break;
    case ASSOCIATING:
        body = header(frame, 0x00, 0, 0);
        body[0] = 0x31;
        body[1] = 0x04;
        body[2] = 10;
        body[3] = 0;
        size = 4 + append_elements(body + 4);
        copy(body + size, wifi_wpa2_rsn_ie, WIFI_WPA2_RSN_BYTES);
        size += WIFI_WPA2_RSN_BYTES;
        break;
    default:
        return;
    }
    esp32s3_wifi_tx(frame, WIFI_HEADER_BYTES + size, station.bssid);
}

static void send_keys(void)
{
    unsigned bytes;
    unsigned message;
    const uint8_t *key = wifi_wpa2_reply(&bytes, &message);
    if (!key) {
        return;
    }
    uint8_t frame[WIFI_HEADER_BYTES + sizeof(eapol_header) + WIFI_WPA2_REPLY_BYTES + WIFI_CCMP_OVERHEAD];
    uint8_t *body = header(frame, 0x08, 1u, 314u);
    if (message == 4) {
        const uint8_t *replay = key + 9;
        if (m4_prepared && equal(replay, m4_replay, sizeof(m4_replay))) {
            frame[1] |= 8u;
            copy(frame + 22, m4_sequence, sizeof(m4_sequence));
        } else {
            m4_prepared = true;
            copy(m4_replay, replay, sizeof(m4_replay));
            copy(m4_sequence, frame + 22, sizeof(m4_sequence));
        }
        last_m4_attempt = xTaskGetTickCount();
    }
    copy(body, eapol_header, sizeof(eapol_header));
    copy(body + sizeof(eapol_header), key, bytes);
    unsigned total = WIFI_HEADER_BYTES + sizeof(eapol_header) + bytes;
    if (message == 6) {
        total = wifi_ccmp_encrypt(&pairwise_key, frame, WIFI_HEADER_BYTES,
                                   sizeof(eapol_header) + bytes, sizeof(frame));
    }
    bool sent = total && esp32s3_wifi_tx(frame, total, station.bssid);
    if (message == 4 && sent) {
        if (station.state == EXCHANGING_KEYS) {
            wifi_ccmp_set_key(&pairwise_key, wifi_wpa2_pairwise_key(), 0, 0);
            wifi_ipv4_init(&ipv4, station.address, station.xid);
            station.state = KEY_REPLY_SENT;
        }
        if (!ipv4.lease_valid) {
            keys_sent_at = xTaskGetTickCount();
        }
        uart0_puts("WIFI_STA_WPA_M4_SENT\r\n");
    } else if (message == 2 && sent) {
        uart0_puts("WIFI_STA_WPA_M2_SENT\r\n");
    }
}

static void refresh_group_key(void)
{
    unsigned revision;
    unsigned index;
    const uint8_t *key;
    const uint8_t *receive_pn;
    if (wifi_wpa2_group_key(&revision, &index, &key, &receive_pn) &&
        revision != group_revision) {
        wifi_ccmp_set_key(&group_key, key, index, receive_pn);
        group_revision = revision;
    }
}

static void put_ip(const uint8_t ip[4])
{
    for (unsigned i = 0; i < 4; ++i) {
        char text[4];
        char *digits = text + sizeof(text) - 1;
        *digits = 0;
        unsigned number = ip[i];
        do {
            *--digits = '0' + number % 10;
            number /= 10;
        } while (number);
        uart0_puts(digits);
        if (i < 3) {
            uart0_puts(".");
        }
    }
}

#if defined(WIFI_RATE_TEST)
static unsigned rate_rx_unicast;
static unsigned rate_rx_rejected;
#endif

static void receive_protected(const uint8_t *frame, unsigned bytes)
{
    unsigned index = wifi_ccmp_key_index(frame, bytes);
    bool unicast = !(frame[4] & 1u);
    struct wifi_ccmp_key *key = unicast ? &pairwise_key : &group_key;
#if defined(WIFI_RATE_TEST)
    rate_rx_unicast += unicast;
#endif
    if (!key->active || index != key->index) {
#if defined(WIFI_RATE_TEST)
        rate_rx_rejected += unicast;
#endif
        return;
    }
    static uint8_t payload[1536];
    unsigned length = wifi_ccmp_decrypt(key, frame, bytes, payload, sizeof(payload));
    if (length < 8 || !equal(payload, eapol_header, 6)) {
#if defined(WIFI_RATE_TEST)
        rate_rx_rejected += unicast;
#endif
        return;
    }
    /* Multicast traffic can arrive before the AP has authorized this station. */
    if (unicast) {
        protected_received = true;
    }
    bool bound = ipv4.lease_valid;
    bool gateway = ipv4.gateway_seen;
    bool ping = ipv4.ping_reply;
    unsigned type = ((unsigned)payload[6] << 8) | payload[7];
    if (type == 0x888e) {
        if (wifi_wpa2_rx(payload + 8, length - 8) == 5) {
            refresh_group_key();
        }
        return;
    }
    wifi_ipv4_input(&ipv4, type, payload + 8, length - 8);
    if (!bound && ipv4.lease_valid) {
        protected_received = true;
        lease_started = xTaskGetTickCount();
        uart0_puts("WIFI_STA_DHCP_BOUND ip=");
        put_ip(ipv4.ip);
        uart0_puts(" router=");
        put_ip(ipv4.router);
        uart0_puts("\r\n");
    }
    if (!gateway && ipv4.gateway_seen) {
        uart0_puts("WIFI_STA_GATEWAY_ARP\r\n");
    }
    if (!ping && ipv4.ping_reply) {
        uart0_puts("WIFI_STA_GATEWAY_PING\r\n");
    }
}

enum { LLC_BYTES = 8 };
enum { NETWORK_FRAME_BYTES = WIFI_HEADER_BYTES + LLC_BYTES + WIFI_IPV4_PACKET_BYTES + WIFI_CCMP_OVERHEAD };
enum { NETWORK_QUEUE_SIZE = 4 };
static struct {
    unsigned bytes;
    uint8_t frame[NETWORK_FRAME_BYTES];
} network_queue[NETWORK_QUEUE_SIZE];
static unsigned network_head;
static unsigned network_count;
static enum wifi_station_data_attempt network_attempt;
#if defined(WIFI_RATE_TEST)
static unsigned rate_queue_full;
#if defined(WIFI_AP_STA_LINK)
static unsigned rate_extra_attempts;
static unsigned rate_extra_confirmed;
#endif
#endif

static void send_network_packet(bool rate)
{
    if (network_count == NETWORK_QUEUE_SIZE) {
#if defined(WIFI_RATE_TEST)
        rate_queue_full += rate;
#endif
        return;
    }
    unsigned tail = (network_head + network_count) % NETWORK_QUEUE_SIZE;
    uint8_t *frame = network_queue[tail].frame;
    uint8_t destination[6];
    unsigned type;
    uint8_t *packet = frame + WIFI_HEADER_BYTES + LLC_BYTES;
    unsigned bytes;
#if defined(WIFI_RATE_TEST)
    if (rate) {
        type = WIFI_ETH_IPV4;
        bytes = wifi_ipv4_rate_output(&ipv4, destination, packet);
    } else
#else
    (void)rate;
#endif
    {
        bytes = wifi_ipv4_output(&ipv4, &type, destination, packet);
    }
    if (!bytes) {
        return;
    }
    uint8_t *llc = header(frame, 0x08, 1, 314);
    copy(frame + 16, destination, sizeof(destination));
    copy(llc, eapol_header, 6);
    llc[6] = type >> 8;
    llc[7] = type;
    unsigned total = wifi_ccmp_encrypt(&pairwise_key, frame, WIFI_HEADER_BYTES,
                                       LLC_BYTES + bytes, NETWORK_FRAME_BYTES);
    if (total >= 256 && ipv4.phase == WIFI_IPV4_READY) {
        network_queue[tail].bytes = total;
        ++network_count;
        return;
    }
    if (total) {
        esp32s3_wifi_tx(frame, total, station.bssid);
    }
}

#if defined(WIFI_RATE_TEST)
static void put_count(unsigned value)
{
    char text[11] = {0};
    unsigned offset = sizeof(text) - 1;
    do {
        text[--offset] = '0' + value % 10u;
        value /= 10u;
    } while (value);
    uart0_puts(text + offset);
}

static void report_attempt(const struct wifi_tx_attempt_stats *attempt)
{
    put_count(attempt->confirmed);
    uart0_puts(",");
    put_count(attempt->unconfirmed);
    uart0_puts(",");
    put_count(attempt->timed_out);
    uart0_puts(",");
    put_count(attempt->errors);
}

static void report_tx(bool ap)
{
    const struct wifi_tx_stats *stats = esp32s3_wifi_tx_stats(ap);
    uart0_puts(ap ? "WIFI_TX_STATS role=ap first=" : "WIFI_TX_STATS role=sta first=");
    report_attempt(&stats->first);
    uart0_puts(" retry=");
    report_attempt(&stats->retry);
    uart0_puts("\r\n");
}

#if defined(WIFI_AP_STA_LINK)
static void report_ap_queue(void)
{
    const struct wifi_ap_queue_stats *stats = wifi_ap_get_queue_stats();
    uart0_puts("WIFI_AP_QUEUE buffered=");
    put_count(stats->buffered);
    uart0_puts(" dozing=");
    put_count(stats->while_dozing);
    uart0_puts(" full=");
    put_count(stats->full);
    uart0_puts(" peak=");
    put_count(stats->peak);
    uart0_puts(" deferred=");
    put_count(stats->deferred);
    uart0_puts(" retry_drops=");
    put_count(stats->retry_drops);
    uart0_puts(" extra_recovered=");
    put_count(stats->extra_recovered);
    uart0_puts(" icmp_prepared=");
    put_count(stats->icmp_prepared);
    uart0_puts(" max_age_ms=");
    put_count(stats->max_age_ms);
    uart0_puts(" protected_rx=");
    put_count(stats->protected_rx);
    uart0_puts(" rejected_rx=");
    put_count(stats->rejected_rx);
    uart0_puts(" replay=");
    put_count(stats->replay_rejected);
    uart0_puts(" mic=");
    put_count(stats->mic_rejected);
    uart0_puts(" mac_confirmed=");
    put_count(stats->mac_confirmed);
    uart0_puts(" pending=");
    put_count(stats->pending);
    uart0_puts("\r\n");
}
#endif

static void station_rate_service(TickType_t now)
{
    enum { TEST_MS = 8000, DRAIN_MS = 400, LATE_SAMPLE_MS = 1000 };
    static bool running;
    static bool sample_late;
    static TickType_t started;
    static TickType_t next_send;
    static TickType_t spacing;
    static unsigned missed_slots;
    static unsigned replies_at_deadline;

    if (!running) {
        if (sample_late) {
            if (now - started < pdMS_TO_TICKS(TEST_MS + DRAIN_MS + LATE_SAMPLE_MS)) {
                return;
            }
            sample_late = false;
            if (ipv4.rate_received >= replies_at_deadline) {
                uart0_puts("WIFI_STA_RATE_LATE received=");
                put_count(ipv4.rate_received - replies_at_deadline);
                uart0_puts("\r\n");
            }
        }
        int command = uart0_getc();
        if (command != 'R' && command != 'M' && command != 'L') {
            return;
        }
        running = true;
        started = now;
        unsigned gap_ms = command == 'L' ? 30u : command == 'M' ? 12u : 6u;
        spacing = pdMS_TO_TICKS(gap_ms);
        next_send = now + spacing;
        missed_slots = 0;
        wifi_ipv4_rate_begin(&ipv4);
        esp32s3_wifi_reset_tx_stats();
        rate_rx_unicast = 0;
        rate_rx_rejected = 0;
        rate_queue_full = 0;
        pairwise_key.replay_rejected = 0;
        pairwise_key.mic_rejected = 0;
#if defined(WIFI_AP_STA_LINK)
        rate_extra_attempts = 0;
        rate_extra_confirmed = 0;
        wifi_ap_reset_queue_stats();
#endif
        uart0_puts("WIFI_STA_RATE_STARTED\r\n");
    }

    if (now - started >= pdMS_TO_TICKS(TEST_MS + DRAIN_MS)) {
        running = false;
        sample_late = true;
        replies_at_deadline = ipv4.rate_received;
        report_tx(false);
        uart0_puts("WIFI_STA_RX unicast=");
        put_count(rate_rx_unicast);
        uart0_puts(" rejected=");
        put_count(rate_rx_rejected);
        uart0_puts(" replay=");
        put_count(pairwise_key.replay_rejected);
        uart0_puts(" mic=");
        put_count(pairwise_key.mic_rejected);
        uart0_puts(" txq_full=");
        put_count(rate_queue_full);
        uart0_puts(" missed_slots=");
        put_count(missed_slots);
        uart0_puts("\r\n");
#if defined(WIFI_AP_STA_LINK)
        uart0_puts("WIFI_STA_EXTRA_RETRY completed=");
        put_count(rate_extra_attempts);
        uart0_puts(" confirmed=");
        put_count(rate_extra_confirmed);
        uart0_puts("\r\n");
        report_tx(true);
        report_ap_queue();
#endif
        uart0_puts("WIFI_STA_RATE_DONE sent=");
        put_count(ipv4.rate_sent);
        uart0_puts(" received=");
        put_count(ipv4.rate_received);
        uart0_puts(" window_ms=8000 payload=300 p95_ms=");
        put_count(wifi_ipv4_rate_p95(&ipv4));
        uart0_puts(" scheduled=");
        put_count((pdMS_TO_TICKS(TEST_MS) - 1u) / spacing);
        uart0_puts("\r\n");
    } else if (now - started < pdMS_TO_TICKS(TEST_MS) && (int32_t)(now - next_send) >= 0) {
        /* Keep the requested cadence without bunching sends after a busy period. */
        unsigned skipped = (now - next_send) / spacing;
        missed_slots += skipped;
        next_send += (skipped + 1u) * spacing;
        send_network_packet(true);
    }
}
#endif

static bool supports_legacy_rate(const uint8_t *elements, unsigned length, unsigned rate)
{
    while (length >= 2 && elements[1] <= length - 2) {
        unsigned size = elements[1];
        if (elements[0] == 1 || elements[0] == 50) {
            for (unsigned i = 0; i < size; ++i) {
                if ((elements[2 + i] & 0x7fu) == rate) {
                    return true;
                }
            }
        }
        elements += size + 2;
        length -= size + 2;
    }
    return false;
}

void wifi_station_received(const uint8_t *frame, unsigned bytes)
{
    if (bytes < WIFI_HEADER_BYTES) {
        return;
    }
    if (station.state == WAITING_FOR_BEACON && frame[0] == 0x80 &&
        equal(frame + 16, station.bssid, sizeof(station.bssid))) {
        enum { BEACON_IE_OFFSET = WIFI_HEADER_BYTES + 12 };
        if (bytes >= BEACON_IE_OFFSET) {
            const uint8_t *elements = frame + BEACON_IE_OFFSET;
            unsigned length = bytes - BEACON_IE_OFFSET;
            esp32s3_wifi_station_set_legacy_rates(supports_legacy_rate(elements, length, 4u),
                                                 supports_legacy_rate(elements, length, 24u));
        }
        station.state = PROBING;
        uart0_puts("WIFI_STA_BEACON\r\n");
        return;
    }
    if (station.state == KEY_REPLY_SENT && (frame[0] & 0x4cu) == 0x08 &&
        (frame[1] & 0x43u) == 0x42u && equal(frame + 10, station.bssid, sizeof(station.bssid)) &&
        ((frame[4] & 1u) || equal(frame + 4, station.address, sizeof(station.address)))) {
        receive_protected(frame, bytes);
        return;
    }
    if (!equal(frame + 4, station.address, sizeof(station.address)) ||
        !equal(frame + 10, station.bssid, sizeof(station.bssid))) {
        return;
    }
    if (station.state == PROBING && frame[0] == 0x50) {
        station.state = AUTHENTICATING;
        esp32s3_wifi_station_auto_ack();
        uart0_puts("WIFI_STA_PROBE_RESPONSE\r\n");
    } else if (station.state == AUTHENTICATING && bytes >= 30 && frame[0] == 0xb0 &&
               frame[24] == 0 && frame[25] == 0 && frame[26] == 2 && frame[27] == 0 &&
               frame[28] == 0 && frame[29] == 0) {
        station.state = ASSOCIATING;
        uart0_puts("WIFI_STA_AUTHENTICATED\r\n");
    } else if (station.state == ASSOCIATING && bytes >= 30 && frame[0] == 0x10 &&
               frame[26] == 0 && frame[27] == 0) {
        station.state = EXCHANGING_KEYS;
        uart0_puts("WIFI_STA_ASSOCIATED\r\n");
    } else if (station.state >= EXCHANGING_KEYS && station.state < DISCONNECTED &&
               (frame[0] == 0xc0 || frame[0] == 0xa0)) {
        station.state = DISCONNECTED;
        uart0_puts("WIFI_STA_DISCONNECTED\r\n");
    }

    if (station.state != EXCHANGING_KEYS && station.state != KEY_REPLY_SENT) {
        return;
    }
    if ((frame[0] & 0x4cu) != 0x08 || (frame[1] & 0x43u) != 2) {
        return;
    }
    unsigned start = (frame[0] & 0x80u) ? 26u : 24u;
    if (start == 26 && (frame[1] & 0x80u)) {
        start += 4;
    }
    if (bytes < start + sizeof(eapol_header) ||
        !equal(frame + start, eapol_header, sizeof(eapol_header))) {
        return;
    }
    start += sizeof(eapol_header);
    unsigned message = wifi_wpa2_rx(frame + start, bytes - start);
    if (message == 1) {
        uart0_puts("WIFI_STA_WPA_M1\r\n");
    } else if (message == 3) {
        refresh_group_key();
        uart0_puts("WIFI_STA_WPA_M3_MIC_OK\r\n");
    } else if (message == 5) {
        refresh_group_key();
    }
}

void wifi_station_start(void)
{
    TickType_t now = xTaskGetTickCount();
    station_run.started = now;
    station_run.last_send = now;
    station_run.last_network = now;
    station_run.last_state = WAITING_FOR_BEACON;
    station_run.last_network_phase = WIFI_IPV4_READY;
    station_run.reported = false;
}

static void retire_network_head(void)
{
    network_head = (network_head + 1) % NETWORK_QUEUE_SIZE;
    --network_count;
    network_attempt = WIFI_STA_SEND;
}

static void service_network_queue(void)
{
    if (esp32s3_wifi_station_data_busy()) {
        enum wifi_tx_result result = esp32s3_wifi_station_data_poll();
        if (result == WIFI_TX_PENDING) {
            return;
        }
        if (result != WIFI_TX_OK && network_attempt == WIFI_STA_SEND && station.state == KEY_REPLY_SENT) {
#if defined(WIFI_AP_STA_LINK)
            network_attempt = WIFI_STA_RETRY_OFDM;
#else
            network_attempt = result == WIFI_TX_UNCONFIRMED ? WIFI_STA_RETRY_CCK : WIFI_STA_RETRY_OFDM;
#endif
            return;
        }
#if defined(WIFI_AP_STA_LINK)
#if defined(WIFI_RATE_TEST)
        if (network_attempt == WIFI_STA_RETRY_OFDM_FINAL) {
            ++rate_extra_attempts;
            rate_extra_confirmed += result == WIFI_TX_OK;
        }
#endif
        if (network_attempt == WIFI_STA_RETRY_OFDM &&
            station.state == KEY_REPLY_SENT) {
            if (result == WIFI_TX_TIMEOUT) {
                network_attempt = WIFI_STA_RETRY_OFDM_FINAL;
                return;
            }
            if (result == WIFI_TX_UNCONFIRMED) {
                network_attempt = WIFI_STA_RETRY_CCK;
                return;
            }
        }
        if (result != WIFI_TX_OK && network_attempt == WIFI_STA_RETRY_OFDM_FINAL && station.state == KEY_REPLY_SENT) {
            network_attempt = WIFI_STA_RETRY_CCK;
            return;
        }
#else
        if (result != WIFI_TX_OK && network_attempt == WIFI_STA_RETRY_OFDM && network_count <= 2 &&
            station.state == KEY_REPLY_SENT) {
            network_attempt = WIFI_STA_RETRY_CCK;
            return;
        }
#endif
        retire_network_head();
#if defined(WIFI_AP_STA_LINK)
        return;
#endif
    }
    if (station.state != KEY_REPLY_SENT) {
        network_count = 0;
        network_attempt = WIFI_STA_SEND;
        return;
    }
#if defined(WIFI_AP_STA_LINK)
    if (network_attempt == WIFI_STA_RETRY_CCK && esp32s3_wifi_ap_data_busy()) {
        return;
    }
#endif
    if (network_count && !esp32s3_wifi_station_data_start(network_queue[network_head].frame,
                                                       network_queue[network_head].bytes, network_attempt)) {
        retire_network_head();
    }
}

void wifi_station_service(void)
{
    if (network_count) {
        service_network_queue();
        if (network_count) {
#if defined(WIFI_RATE_TEST)
            TickType_t now = xTaskGetTickCount();
            bool lease_valid = ipv4.lease_valid && (now - lease_started) / configTICK_RATE_HZ < ipv4.lease_seconds;
            if (station.state == KEY_REPLY_SENT && ipv4.phase == WIFI_IPV4_READY && lease_valid &&
                !ipv4.arp_pending && !wifi_wpa2_has_reply()) {
                station_rate_service(now);
            }
#endif
            return;
        }
    }
#if defined(WIFI_AP_STA_LINK)
    if (esp32s3_wifi_ap_data_busy()) {
#if defined(WIFI_RATE_TEST)
        TickType_t now = xTaskGetTickCount();
        if (station.state == KEY_REPLY_SENT && ipv4.phase == WIFI_IPV4_READY &&
            ipv4.lease_valid && (now - lease_started) / configTICK_RATE_HZ < ipv4.lease_seconds &&
            !ipv4.arp_pending && !wifi_wpa2_has_reply()) {
            station_rate_service(now);
        }
#endif
        return;
    }
#endif
    send_keys();
    TickType_t now = xTaskGetTickCount();
    if (m4_prepared && !protected_received && station.state != DISCONNECTED &&
        m4_retries < 3 && now - last_m4_attempt >= (pdMS_TO_TICKS(100) << m4_retries) &&
        wifi_wpa2_retry_m4()) {
        ++m4_retries;
        uart0_puts("WIFI_STA_WPA_M4_RETRY\r\n");
        send_keys();
        now = xTaskGetTickCount();
    }
    if (station.state != station_run.last_state || now - station_run.last_send >= pdMS_TO_TICKS(100)) {
        station_run.last_state = station.state;
        station_run.last_send = now;
        advance();
    }
    if (station.state == KEY_REPLY_SENT && now - keys_sent_at >= pdMS_TO_TICKS(350)) {
        if (ipv4.lease_valid &&
            (now - lease_started) / configTICK_RATE_HZ >= ipv4.lease_seconds) {
            ++station.xid[3];
            wifi_ipv4_init(&ipv4, station.address, station.xid);
            uart0_puts("WIFI_STA_LEASE_EXPIRED\r\n");
        }
        if (ipv4.arp_pending || ipv4.phase != station_run.last_network_phase ||
            now - station_run.last_network >= pdMS_TO_TICKS(1000)) {
            if (ipv4.phase != station_run.last_network_phase) {
                if (ipv4.phase == WIFI_DHCP_DISCOVER) {
                    uart0_puts("WIFI_STA_DHCP_DISCOVER\r\n");
                } else if (ipv4.phase == WIFI_DHCP_REQUEST) {
                    uart0_puts("WIFI_STA_DHCP_OFFER\r\n");
                }
            }
            station_run.last_network_phase = ipv4.phase;
            station_run.last_network = now;
            send_network_packet(false);
        }
    }
    if (!station_run.reported && (ipv4.ping_reply || now - station_run.started >= pdMS_TO_TICKS(26000))) {
        if (station.state != KEY_REPLY_SENT) {
            uart0_puts("WIFI_STA_LINK_NOT_ESTABLISHED\r\n");
            station.state = DISCONNECTED;
        } else if (!ipv4.lease_valid) {
            uart0_puts("WIFI_STA_DHCP_FAILED\r\n");
        }
        uart0_puts("WIFI_STA_TEST_DONE\r\n");
        station_run.reported = true;
    }
#if defined(WIFI_RATE_TEST)
    if (station.state == KEY_REPLY_SENT && ipv4.phase == WIFI_IPV4_READY) {
        station_rate_service(now);
    }
#endif
}

#if !defined(WIFI_AP_STA_LINK)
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
        struct wifi_rfpll_status synthesizer;
        if (esp32s3_wifi_rfpll_tune(CHANNEL, &synthesizer) == WIFI_RFPLL_CAL_DONE &&
            esp32s3_wifi_phy_rx_enable()) {
            esp32s3_wifi_phy_use_packet_rx();
            esp32s3_wifi_rx_enable(rx);
            return true;
        }
    }
    return false;
}

static void station_task(void *data)
{
    (void)data;
    struct wifi_rx_status rx;
    if (!wifi_station_provision()) {
        uart0_puts("WIFI_STA_PROVISION_FAILED\r\n");
    } else if (!start_radio(&rx)) {
        uart0_puts("WIFI_STA_RADIO_FAILED\r\n");
    } else {
        wifi_station_configure_interface();
        wifi_station_start();
        for (;;) {
            bool receive_backlog = true;
            for (unsigned i = 0; i < 8; ++i) {
                struct wifi_beacon beacon;
                unsigned completed = rx.dma_completed;
                esp32s3_wifi_rx_poll(&rx, &beacon);
                if (completed == rx.dma_completed) {
                    receive_backlog = false;
                    break;
                }
            }
            wifi_station_service();
            if (!receive_backlog && !esp32s3_wifi_station_data_busy()) {
                vTaskDelay(1);
            }
        }
    }
    uart0_puts("WIFI_STA_TEST_DONE\r\n");
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

void wifi_station_create(void)
{
    TaskHandle_t handle = xTaskCreateStatic(station_task, "wifi-sta", STACK_WORDS, NULL, 1, stack, &task);
    configASSERT(handle != NULL);
}
#endif
