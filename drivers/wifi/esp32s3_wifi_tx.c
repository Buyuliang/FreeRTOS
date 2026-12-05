#include "esp32s3_wifi_tx.h"

#include "board.h"
#include "esp32s3_wifi_rx.h"
#include "mmio.h"

#define PHY_PBUS 0x60006104u
#define PHY_MODE 0x6000610cu
#define PHY_CLOCKS 0x60006110u
#define PHY_GAIN 0x6001c02cu
#define PHY_PBUS_AUTOMATIC (1u << 27)
#define PHY_STATION_PBUS 0x5ffe8004u
#define PHY_PACKET_CLOCKS 0x01000050u

#define MAC_TX_CONFIGURATION 0x60033d04u
#define MAC_TX_START 0x60033d08u
#define MAC_TX_COMPLETE 0x60033cb0u
#define MAC_TX_CLEAR_COMPLETE 0x60033cacu
#define MAC_TX_ERROR 0x60033ca8u
#define MAC_TX_CLEAR_ERROR 0x60033ca4u
#define MAC_TX_RESULT 0x60034320u
#define MAC_TX_RESULT_ERROR (0xfu << 12)
#if defined(WIFI_AP_STA_LINK)
#define MAC_TX_ENABLE (3u << 30)
#define MAC_TX_DESCRIPTOR 0x01200000u
#else
#define MAC_TX_DESCRIPTOR 0xc1200000u
#endif
#define MAC_TX_BEACON (1u << 22)
#define MAC_TX_PLCP1 0x600342f8u
#define MAC_TX_PLCP1_EXT 0x600342fcu
#define MAC_TX_FRAME_LENGTH 0x60034310u
#define MAC_TX_PLCP2 0x60034314u
#define MAC_TX_DURATION 0x60034318u
#define MAC_RANDOM 0x6003507cu
#define MAC_TX_ACCESS_BASE 0x0200000au
#define MAC_TX_BACKOFF_SHIFT 12u

#define ANALOG_GATE 0x6000e044u
#define ANALOG_ROUTE 0x6000e048u
#define ANALOG_I2C_MASTER_1 0x6000e004u
#define RFTX_SLAVE 0x64u
#define RFTX_GATE (1u << 8)
#define ANALOG_I2C_BUSY (1u << 25)
#define ANALOG_I2C_START (1u << 26)
#define ANALOG_I2C_WRITE (1u << 24)

enum { FRAME_CAPACITY = 512, FCS_BYTES = 4, DMA_MARGIN = 32 };
enum { RATE_CCK_1M = 0, RATE_CCK_2M = 1, RATE_OFDM_12M = 0x0a, RATE_OFDM_6M = 0x0b };
enum { DEFAULT_TX_QUEUE = 0, BEST_EFFORT_TX_QUEUE = 2, MAC_QUEUE_STRIDE = 8, PLCP_QUEUE_STRIDE = 76 };
enum tx_retry { RETRY_INLINE, FALLBACK_CCK };

static _Alignas(4) uint8_t tx_buffer[FRAME_CAPACITY];
struct tx_dma_descriptor {
    uint32_t control;
    uint32_t buffer;
    uint32_t next;
};
static _Alignas(4) volatile struct tx_dma_descriptor tx_descriptor;
#if defined(WIFI_STA_LINK)
static _Alignas(4) uint8_t station_queue_buffer[FRAME_CAPACITY];
static _Alignas(4) volatile struct tx_dma_descriptor station_descriptor;
#endif
static bool ap_ofdm;
#if defined(WIFI_AP_STA_LINK)
static unsigned ap_ofdm_rate;
static unsigned ap_ofdm_run;
#endif

#if defined(WIFI_AP_STA_LINK)
static bool tx_trim_ready;
#endif

struct radio_trim {
    uint32_t gate;
    uint32_t route;
    uint8_t reg4;
    uint8_t reg8;
};

struct radio_state {
    uint32_t bus;
    uint32_t mode;
    uint32_t clocks;
    uint32_t gain;
    struct radio_trim trim;
    bool trimmed;
};

#if defined(WIFI_AP_STA_LINK)
static struct {
    uint32_t started;
    uint32_t timeout;
    bool active;
    bool retry;
} ap_transfer;
#endif

#if defined(WIFI_STA_LINK)
static struct {
#if !defined(WIFI_AP_STA_LINK)
    struct radio_state radio;
#endif
    uint32_t started;
    uint32_t timeout;
    unsigned queue;
    bool active;
    bool first_attempt;
} station_transfer;
static bool station_peer_2m;
static bool station_peer_12m;
static unsigned station_ofdm_run;
#endif

static uint32_t cycles(void)
{
    uint32_t value;
    __asm__ volatile ("rsr.ccount %0" : "=a"(value));
    return value;
}

static void delay_us(unsigned us)
{
    uint32_t start = cycles();
    uint32_t span = (board_cpu_hz() / 1000000u) * us;
    while (cycles() - start < span) {
    }
}

static bool wait_for_i2c(void)
{
    uint32_t start = cycles();
    uint32_t timeout = board_cpu_hz() / 10000u;
    do {
        if (!(MMIO32(ANALOG_I2C_MASTER_1) & ANALOG_I2C_BUSY)) {
            return true;
        }
    } while (cycles() - start < timeout);
    return false;
}

static bool rftx_transfer(unsigned reg, uint32_t write, uint8_t *value)
{
    if (!wait_for_i2c()) {
        return false;
    }
    MMIO32(ANALOG_I2C_MASTER_1) = ANALOG_I2C_START | write | (reg << 8) | RFTX_SLAVE;
    delay_us(2);
    if (!wait_for_i2c()) {
        return false;
    }
    if (value) {
        *value = (uint8_t)(MMIO32(ANALOG_I2C_MASTER_1) >> 16);
    }
    return true;
}

static bool rftx_write(unsigned reg, uint8_t value)
{
    return rftx_transfer(reg, ANALOG_I2C_WRITE | ((uint32_t)value << 16), 0);
}

static void open_rftx_bus(const struct radio_trim *trim)
{
    MMIO32(ANALOG_ROUTE) = (trim->route & 0xfffe000fu) | 0x0001ff40u;
    MMIO32(ANALOG_GATE) = ~RFTX_GATE;
}

static void close_rftx_bus(const struct radio_trim *trim)
{
    MMIO32(ANALOG_GATE) = trim->gate;
    MMIO32(ANALOG_ROUTE) = trim->route;
}

static bool apply_trim(struct radio_trim *trim)
{
    trim->gate = MMIO32(ANALOG_GATE);
    trim->route = MMIO32(ANALOG_ROUTE);
    open_rftx_bus(trim);
    bool read = rftx_transfer(4, 0, &trim->reg4) && rftx_transfer(8, 0, &trim->reg8);
    uint8_t value4;
    uint8_t value8;
    bool applied = read && rftx_write(4, 0x44) && rftx_write(8, 0x94) &&
                   rftx_transfer(4, 0, &value4) && value4 == 0x44 &&
                   rftx_transfer(8, 0, &value8) && value8 == 0x94;
    if (read && !applied) {
        rftx_write(4, trim->reg4);
        rftx_write(8, trim->reg8);
    }
    close_rftx_bus(trim);
    return applied;
}

#if !defined(WIFI_AP_STA_LINK)
static void restore_trim(const struct radio_trim *trim)
{
    open_rftx_bus(trim);
    rftx_write(4, trim->reg4);
    rftx_write(8, trim->reg8);
    close_rftx_bus(trim);
}
#endif

void esp32s3_wifi_station_address(uint8_t address[6])
{
    uint32_t first = MMIO32(0x60007048u);
    uint32_t last = MMIO32(0x60007044u);
    address[0] = first >> 8;
    address[1] = first;
    for (unsigned i = 0; i < 4; ++i) {
        address[2 + i] = last >> (24u - i * 8u);
    }
}

void esp32s3_wifi_packet_mode(void)
{
    MMIO32(PHY_PBUS) = PHY_STATION_PBUS;
    MMIO32(PHY_MODE) |= PHY_PBUS_AUTOMATIC;
    MMIO32(PHY_CLOCKS) = PHY_PACKET_CLOCKS;
}

void esp32s3_wifi_station_auto_ack(void)
{
    esp32s3_wifi_packet_mode();
    esp32s3_wifi_rx_set_promiscuous(false);
}

static void latch_gain(uint32_t gain)
{
    MMIO32(PHY_GAIN) = gain | (1u << 23);
    delay_us(2);
    MMIO32(PHY_GAIN) = gain & ~(1u << 23);
}

static volatile struct tx_dma_descriptor *queue_descriptor(unsigned queue)
{
#if defined(WIFI_STA_LINK)
    if (queue == BEST_EFFORT_TX_QUEUE) {
        return &station_descriptor;
    }
#else
    (void)queue;
#endif
    return &tx_descriptor;
}

static uint32_t start_tx(unsigned queue, unsigned bytes, uint32_t flags)
{
    volatile struct tx_dma_descriptor *descriptor = queue_descriptor(queue);
    descriptor->control = 0xc0000000u | (bytes << 12) | (bytes + DMA_MARGIN);
    __asm__ volatile ("memw" ::: "memory");
    MMIO32(MAC_TX_CLEAR_COMPLETE) = 1u << queue;
    MMIO32(MAC_TX_CLEAR_ERROR) = 0x10001u << queue;
#if defined(WIFI_AP_STA_LINK)
    volatile uint32_t *start_reg = &MMIO32(MAC_TX_START - MAC_QUEUE_STRIDE * queue);
    *start_reg = flags | ((uint32_t)(uintptr_t)descriptor & 0xfffffu);
    __asm__ volatile ("memw" ::: "memory");
    uint32_t start = cycles();
    *start_reg |= MAC_TX_ENABLE;
#else
    uint32_t start = cycles();
    MMIO32(MAC_TX_START - MAC_QUEUE_STRIDE * queue) = flags | ((uint32_t)(uintptr_t)descriptor & 0xfffffu);
#endif
    return start;
}

static enum wifi_tx_result poll_tx(unsigned queue, uint32_t start, uint32_t timeout, bool verify_result)
{
    enum wifi_tx_result result;
    if (MMIO32(MAC_TX_COMPLETE) & (1u << queue)) {
        uint32_t result_reg = MAC_TX_RESULT - PLCP_QUEUE_STRIDE * queue;
        result = verify_result && (MMIO32(result_reg) & MAC_TX_RESULT_ERROR) ? WIFI_TX_UNCONFIRMED : WIFI_TX_OK;
    } else if (MMIO32(MAC_TX_ERROR) & (0x10001u << queue)) {
        result = WIFI_TX_ERROR;
    } else if (cycles() - start >= timeout) {
        result = WIFI_TX_TIMEOUT;
    } else {
        return WIFI_TX_PENDING;
    }
#if defined(WIFI_AP_STA_LINK)
    MMIO32(MAC_TX_START - MAC_QUEUE_STRIDE * queue) &= ~MAC_TX_ENABLE;
#else
    MMIO32(MAC_TX_START - MAC_QUEUE_STRIDE * queue) = 0;
#endif
    return result;
}

static enum wifi_tx_result send_once(unsigned bytes, uint32_t flags, uint32_t timeout, bool verify_result)
{
    uint32_t start = start_tx(DEFAULT_TX_QUEUE, bytes, flags);
    enum wifi_tx_result result;
    do {
        result = poll_tx(DEFAULT_TX_QUEUE, start, timeout, verify_result);
    } while (result == WIFI_TX_PENDING);
    return result;
}

static void set_rate(unsigned bytes, unsigned rate, unsigned duration)
{
    tx_buffer[2] = duration;
    tx_buffer[3] = duration >> 8;
    MMIO32(MAC_TX_PLCP1) = (1u << 29) | (rate << 12) | bytes;
    MMIO32(MAC_TX_PLCP2) = 0x00400020u | (rate << 6);
    MMIO32(MAC_TX_DURATION) = duration * 0x10001u;
}

static void set_data_backoff(void)
{
    /* The MAC queue takes a slot count. Draw a fresh count for each attempt. */
    unsigned contention_window = (tx_buffer[1] & (1u << 3)) ? 31u : 15u;
    unsigned backoff = MMIO32(MAC_RANDOM) & contention_window;
    MMIO32(MAC_TX_CONFIGURATION) = MAC_TX_ACCESS_BASE | (backoff << MAC_TX_BACKOFF_SHIFT);
}

#if defined(WIFI_RATE_TEST) && defined(WIFI_STA_LINK)
static struct wifi_tx_stats tx_stats[2];

void esp32s3_wifi_reset_tx_stats(void)
{
    tx_stats[0] = (struct wifi_tx_stats){0};
    tx_stats[1] = (struct wifi_tx_stats){0};
}

const struct wifi_tx_stats *esp32s3_wifi_tx_stats(bool ap)
{
    return &tx_stats[ap];
}

static void count_attempt(bool ap, bool retry, enum wifi_tx_result result)
{
    struct wifi_tx_stats *stats = &tx_stats[ap];
    struct wifi_tx_attempt_stats *attempt = retry ? &stats->retry : &stats->first;
    switch (result) {
    case WIFI_TX_OK:
        ++attempt->confirmed;
        break;
    case WIFI_TX_UNCONFIRMED:
        ++attempt->unconfirmed;
        break;
    case WIFI_TX_TIMEOUT:
        ++attempt->timed_out;
        break;
    case WIFI_TX_ERROR:
        ++attempt->errors;
        break;
    case WIFI_TX_PENDING:
        break;
    }
}
#endif

static bool frame_fits(unsigned bytes)
{
    return bytes >= 24 && bytes <= FRAME_CAPACITY - FCS_BYTES - DMA_MARGIN;
}

static unsigned load_frame(const uint8_t *frame, unsigned bytes, unsigned queue, uint8_t *buffer)
{
    unsigned air_bytes = bytes + FCS_BYTES;
    for (unsigned i = 0; i < bytes; ++i) {
        buffer[i] = frame[i];
    }
    for (unsigned i = bytes; i < air_bytes + DMA_MARGIN; ++i) {
        buffer[i] = 0;
    }
    volatile struct tx_dma_descriptor *descriptor = queue_descriptor(queue);
    descriptor->buffer = (uint32_t)(uintptr_t)buffer;
    descriptor->next = 0;
    return air_bytes;
}

static void prepare_default_queue(unsigned air_bytes)
{
    MMIO32(MAC_TX_CONFIGURATION) = 0x0200100au;
    MMIO32(MAC_TX_PLCP1_EXT) = 0;
    MMIO32(MAC_TX_FRAME_LENGTH) = (1u << 22) | air_bytes;
}

static void prepare_radio(struct radio_state *radio, const uint8_t bssid[6])
{
#if defined(WIFI_AP_STA_LINK)
    /* Both MAC interfaces keep one RF channel. */
    if (!tx_trim_ready && apply_trim(&radio->trim)) {
        tx_trim_ready = true;
    }
#else
    radio->trimmed = apply_trim(&radio->trim);
#endif
    radio->bus = MMIO32(PHY_PBUS);
    radio->mode = MMIO32(PHY_MODE);
    radio->clocks = MMIO32(PHY_CLOCKS);
    radio->gain = MMIO32(PHY_GAIN);
    MMIO32(PHY_PBUS) = PHY_STATION_PBUS;
    MMIO32(PHY_MODE) = radio->mode | PHY_PBUS_AUTOMATIC;
    latch_gain((radio->gain & 0xffffffu) | 0x32000000u);
    MMIO32(0x6001d000u) = (MMIO32(0x6001d000u) & 0xffe007ffu) | 0xa000u;
    MMIO32(0x6001d06cu) = 0x06e2b49eu;
    MMIO32(0x6001c400u) &= 0xfff8ffffu;
    MMIO32(PHY_CLOCKS) = PHY_PACKET_CLOCKS;

#if defined(WIFI_STA_LINK)
    (void)bssid;
#else
    MMIO32(0x60033000u) = (uint32_t)bssid[0] | ((uint32_t)bssid[1] << 8) |
                         ((uint32_t)bssid[2] << 16) | ((uint32_t)bssid[3] << 24);
    MMIO32(0x60033004u) = bssid[4] | (bssid[5] << 8);
    MMIO32(0x60033020u) = 0xffffffffu;
    MMIO32(0x60033024u) = 0x1ffffu;
    MMIO32(0x60033060u) = 0xffffffffu;
    MMIO32(0x60033064u) = 0x1ffffu;
#endif
}

static void restore_radio(const struct radio_state *radio)
{
    MMIO32(PHY_CLOCKS) = radio->clocks;
    MMIO32(PHY_MODE) = radio->mode;
    MMIO32(PHY_PBUS) = radio->bus;
    latch_gain(radio->gain);
#if !defined(WIFI_AP_STA_LINK)
    if (radio->trimmed) {
        restore_trim(&radio->trim);
    }
#endif
}

#if defined(WIFI_AP_STA_LINK)
static struct radio_state shared_radio;
static unsigned radio_users;

static void acquire_radio(const uint8_t bssid[6])
{
    if (!radio_users++) {
        prepare_radio(&shared_radio, bssid);
    }
}

static void release_radio(void)
{
    if (!--radio_users) {
        restore_radio(&shared_radio);
    }
}
#endif

static enum wifi_tx_result transmit(const uint8_t *frame, unsigned bytes, const uint8_t bssid[6],
                                    bool ap_frame, enum tx_retry retry_policy)
{
    if (!frame_fits(bytes)) {
        return WIFI_TX_ERROR;
    }
#if defined(WIFI_AP_STA_LINK)
    if (ap_transfer.active) {
        return WIFI_TX_ERROR;
    }
#endif
    bool radio_owned_by_station = false;
#if defined(WIFI_STA_LINK)
    radio_owned_by_station = station_transfer.active;
    if (radio_owned_by_station && (!ap_frame || station_transfer.queue == DEFAULT_TX_QUEUE)) {
        return WIFI_TX_ERROR;
    }
#endif
    struct radio_state radio;
    unsigned air_bytes = load_frame(frame, bytes, DEFAULT_TX_QUEUE, tx_buffer);
    if (!radio_owned_by_station) {
        prepare_radio(&radio, bssid);
    }
    prepare_default_queue(air_bytes);
    unsigned duration = frame[2] | (frame[3] << 8);

    uint32_t flags = MAC_TX_DESCRIPTOR | MAC_TX_BEACON;
    if (ap_frame && frame[0] != 0x80) {
        flags &= ~MAC_TX_BEACON;
    }
    bool unicast = !(frame[4] & 1u);
    bool fast_data = (!ap_frame || ap_ofdm) && unicast && bytes >= 256 &&
                     (frame[0] & 0x0cu) == 8 && (frame[1] & 0x40u);
    unsigned hz = board_cpu_hz();
    unsigned timeout = hz / (ap_frame ? 125u : 25u);
    /* Reserve SIFS plus the ACK airtime at the selected basic response rate. */
    bool fallback = retry_policy == FALLBACK_CCK;
    bool ofdm = fast_data && !fallback;
    if (fallback) {
        tx_buffer[1] |= 1u << 3;
    }
    unsigned rate = fallback && ap_frame ? RATE_CCK_2M : RATE_CCK_1M;
    unsigned data_duration = fallback && ap_frame ? 258u : duration;
    unsigned ofdm_rate = RATE_OFDM_6M;
#if defined(WIFI_AP_STA_LINK)
    if (ap_frame && !(frame[1] & (1u << 3)) && ap_ofdm_run >= 4u) {
        ofdm_rate = ap_ofdm_rate;
    }
#endif
    set_rate(air_bytes, ofdm ? ofdm_rate : rate, ofdm ? 54u : data_duration);
    unsigned first_timeout = fallback ? hz / (ap_frame ? 330u : 200u) : timeout;
    if (ofdm) {
        first_timeout = hz / (ap_frame ? 330u : 400u);
    }
#if defined(WIFI_AP_STA_LINK)
    if (ap_frame && frame[0] == 0x80) {
        first_timeout = hz / 400u;
    }
#endif
    bool use_backoff = ap_frame && fast_data;
#if defined(WIFI_AP_STA_LINK)
    use_backoff |= fast_data;
#endif
    if (use_backoff) {
        set_data_backoff();
    }
    enum wifi_tx_result result = send_once(air_bytes, flags, first_timeout, ap_frame || fast_data);
#if defined(WIFI_AP_STA_LINK)
    if (ap_frame && ofdm && !(frame[1] & (1u << 3))) {
        if (result == WIFI_TX_OK && ap_ofdm_run < 4u) {
            ++ap_ofdm_run;
        } else if (result == WIFI_TX_UNCONFIRMED || result == WIFI_TX_ERROR) {
            ap_ofdm_run = 0;
        }
    }
#endif
#if defined(WIFI_RATE_TEST) && defined(WIFI_STA_LINK)
    if (fast_data) {
        count_attempt(ap_frame, (tx_buffer[1] & 0x08u) != 0, result);
    }
#endif
    /* A TX queue timeout can be channel contention. Leave the medium to the other interface. */
    bool deferred = ap_frame && (frame[1] & 0x08u);
    if (fast_data && retry_policy == RETRY_INLINE && !deferred && result != WIFI_TX_OK &&
        (!ap_frame || result == WIFI_TX_UNCONFIRMED)) {
        tx_buffer[1] |= 1u << 3;
        set_data_backoff();
        unsigned retry_rate = ap_frame ? RATE_CCK_2M : RATE_CCK_1M;
        unsigned retry_duration = ap_frame ? 258u : duration;
#if defined(WIFI_AP_STA_LINK)
        if (ap_frame && ofdm_rate != RATE_OFDM_6M) {
            retry_rate = RATE_OFDM_6M;
            retry_duration = 54u;
        }
#endif
        set_rate(air_bytes, retry_rate, retry_duration);
        result = send_once(air_bytes, flags, hz / (ap_frame ? 330u : 200u), true);
#if defined(WIFI_RATE_TEST) && defined(WIFI_STA_LINK)
        count_attempt(ap_frame, true, result);
#endif
    }
    for (unsigned retry = 0; ap_frame && unicast && !fast_data && result != WIFI_TX_OK && retry < 3; ++retry) {
        /* Retry the same MPDU, including its sequence number and CCMP PN. */
        tx_buffer[1] |= 1u << 3;
        delay_us(250);
        result = send_once(air_bytes, flags, timeout, true);
    }
    if (!radio_owned_by_station) {
        restore_radio(&radio);
    }
    return result;
}

bool esp32s3_wifi_tx(const uint8_t *frame, unsigned bytes, const uint8_t bssid[6])
{
    return transmit(frame, bytes, bssid, false, RETRY_INLINE) == WIFI_TX_OK;
}

bool esp32s3_wifi_ap_tx(const uint8_t *frame, unsigned bytes, const uint8_t bssid[6])
{
    return transmit(frame, bytes, bssid, true, RETRY_INLINE) == WIFI_TX_OK;
}

void esp32s3_wifi_ap_set_ofdm(unsigned rates)
{
    ap_ofdm = (rates & WIFI_AP_OFDM_6M) != 0;
#if defined(WIFI_AP_STA_LINK)
    ap_ofdm_run = 0;
    ap_ofdm_rate = rates & WIFI_AP_OFDM_12M ? RATE_OFDM_12M : RATE_OFDM_6M;
#endif
}

#if defined(WIFI_AP_STA_LINK)
bool esp32s3_wifi_ap_data_retry(const uint8_t *frame, unsigned bytes, const uint8_t bssid[6])
{
    return transmit(frame, bytes, bssid, true, FALLBACK_CCK) == WIFI_TX_OK;
}
#endif

#if defined(WIFI_STA_LINK)
static void prepare_station_ofdm(unsigned air_bytes, bool retry, unsigned rate)
{
    const unsigned plcp_offset = PLCP_QUEUE_STRIDE * BEST_EFFORT_TX_QUEUE;
    const unsigned mac_offset = MAC_QUEUE_STRIDE * BEST_EFFORT_TX_QUEUE;
    unsigned backoff = MMIO32(MAC_RANDOM) & (retry ? 31u : 15u);
    station_queue_buffer[2] = 54;
    station_queue_buffer[3] = 0;
    /* This station sends non-QoS data and uses the two-slot DIFS. */
    MMIO32(MAC_TX_CONFIGURATION - mac_offset) = 0x020003ffu | (backoff << MAC_TX_BACKOFF_SHIFT);
    MMIO32(MAC_TX_PLCP1 - plcp_offset) = (1u << 19) | (rate << 12) | air_bytes;
    MMIO32(MAC_TX_PLCP1_EXT - plcp_offset) = 1u << 20;
    MMIO32(MAC_TX_FRAME_LENGTH - plcp_offset) = (1u << 22) | air_bytes;
    MMIO32(MAC_TX_PLCP2 - plcp_offset) = 0x004002e0u;
    MMIO32(MAC_TX_DURATION - plcp_offset) = 0;
}

bool esp32s3_wifi_station_data_start(const uint8_t *frame, unsigned bytes,
                                    enum wifi_station_data_attempt attempt)
{
    if (station_transfer.active || !frame_fits(bytes)) {
        return false;
    }
    bool cck = attempt == WIFI_STA_RETRY_CCK;
#if defined(WIFI_AP_STA_LINK)
    if (cck && ap_transfer.active) {
        return false;
    }
#endif
    station_transfer.first_attempt = attempt == WIFI_STA_SEND;
    station_transfer.queue = cck ? DEFAULT_TX_QUEUE : BEST_EFFORT_TX_QUEUE;
    uint8_t *buffer = cck ? tx_buffer : station_queue_buffer;
    unsigned air_bytes = load_frame(frame, bytes, station_transfer.queue, buffer);
#if defined(WIFI_AP_STA_LINK)
    acquire_radio(0);
#else
    prepare_radio(&station_transfer.radio, 0);
#endif
    if (attempt != WIFI_STA_SEND) {
        buffer[1] |= 1u << 3;
    }
    if (cck) {
        prepare_default_queue(air_bytes);
        set_rate(air_bytes, station_peer_2m ? RATE_CCK_2M : RATE_CCK_1M,
                 station_peer_2m ? 258u : 314u);
#if defined(WIFI_AP_STA_LINK)
        set_data_backoff();
#endif
    } else {
        unsigned rate = station_transfer.first_attempt && station_peer_12m && station_ofdm_run >= 4u
                            ? RATE_OFDM_12M : RATE_OFDM_6M;
        prepare_station_ofdm(air_bytes, !station_transfer.first_attempt, rate);
    }
    unsigned timeout_100us = cck ? (station_peer_2m ? 42u : 55u) : 40u;
#if defined(WIFI_AP_STA_LINK)
    if (attempt == WIFI_STA_RETRY_OFDM) {
        timeout_100us = 30u;
    } else if (attempt == WIFI_STA_RETRY_OFDM_FINAL) {
        timeout_100us = 30u;
    }
#endif
    station_transfer.timeout = (board_cpu_hz() / 10000u) * timeout_100us;
    station_transfer.started = start_tx(station_transfer.queue, air_bytes, MAC_TX_DESCRIPTOR | MAC_TX_BEACON);
    station_transfer.active = true;
    return true;
}

enum wifi_tx_result esp32s3_wifi_station_data_poll(void)
{
    if (!station_transfer.active) {
        return WIFI_TX_ERROR;
    }
    enum wifi_tx_result result = poll_tx(station_transfer.queue, station_transfer.started, station_transfer.timeout, true);
    if (result != WIFI_TX_PENDING) {
        if (station_transfer.first_attempt) {
            if (result != WIFI_TX_OK) {
                station_ofdm_run = 0;
            } else if (station_ofdm_run < 4u) {
                ++station_ofdm_run;
            }
        }
#if defined(WIFI_RATE_TEST)
        const uint8_t *buffer = station_transfer.queue == DEFAULT_TX_QUEUE ? tx_buffer : station_queue_buffer;
        count_attempt(false, (buffer[1] & 0x08u) != 0, result);
#endif
#if defined(WIFI_AP_STA_LINK)
        release_radio();
#else
        restore_radio(&station_transfer.radio);
#endif
        station_transfer.active = false;
    }
    return result;
}

bool esp32s3_wifi_station_data_busy(void)
{
    return station_transfer.active;
}

void esp32s3_wifi_station_set_legacy_rates(bool supports_2m, bool supports_12m)
{
    station_peer_2m = supports_2m;
    station_peer_12m = supports_12m;
    station_ofdm_run = 0;
}
#endif

#if defined(WIFI_AP_STA_LINK)
bool esp32s3_wifi_ap_data_supported(const uint8_t *frame, unsigned bytes)
{
    return ap_ofdm && bytes >= 256 && frame_fits(bytes) && !(frame[4] & 1u) &&
           (frame[0] & 0x0cu) == 8 && (frame[1] & 0x40u);
}

bool esp32s3_wifi_ap_data_start(const uint8_t *frame, unsigned bytes, const uint8_t bssid[6])
{
    if (ap_transfer.active || (station_transfer.active && !esp32s3_wifi_ap_tx_available()) ||
        !esp32s3_wifi_ap_data_supported(frame, bytes)) {
        return false;
    }
    unsigned air_bytes = load_frame(frame, bytes, DEFAULT_TX_QUEUE, tx_buffer);
    acquire_radio(bssid);
    prepare_default_queue(air_bytes);
    ap_transfer.retry = (frame[1] & 0x08u) != 0;
    unsigned rate = ap_ofdm_run >= 4u ? ap_ofdm_rate : RATE_OFDM_6M;
    set_rate(air_bytes, rate, 54u);
    set_data_backoff();
    ap_transfer.timeout = board_cpu_hz() / 140u;
    ap_transfer.started = start_tx(DEFAULT_TX_QUEUE, air_bytes, MAC_TX_DESCRIPTOR);
    ap_transfer.active = true;
    return true;
}

bool esp32s3_wifi_ap_data_busy(void)
{
    return ap_transfer.active;
}

enum wifi_tx_result esp32s3_wifi_ap_data_poll(void)
{
    if (!ap_transfer.active) {
        return WIFI_TX_ERROR;
    }
    enum wifi_tx_result result = poll_tx(DEFAULT_TX_QUEUE, ap_transfer.started,
                                        ap_transfer.timeout, true);
    if (result == WIFI_TX_PENDING) {
        return result;
    }
    if (result == WIFI_TX_OK && !ap_transfer.retry && ap_ofdm_run < 4u) {
        ++ap_ofdm_run;
    } else if (result == WIFI_TX_UNCONFIRMED || result == WIFI_TX_ERROR) {
        ap_ofdm_run = 0;
    }
#if defined(WIFI_RATE_TEST)
    count_attempt(true, ap_transfer.retry, result);
#endif
    release_radio();
    ap_transfer.active = false;
    return result;
}

bool esp32s3_wifi_ap_tx_available(void)
{
    if (ap_transfer.active) {
        return false;
    }
    if (!station_transfer.active) {
        return true;
    }
    /* Give the STA queue a short head start before submitting another local AP frame. */
    const uint32_t head_start = (board_cpu_hz() / 10000u) * 9u;
    return station_transfer.queue != DEFAULT_TX_QUEUE &&
           cycles() - station_transfer.started >= head_start;
}
#endif
