#include "esp32s3_wifi_rx.h"

#include "FreeRTOS.h"
#include "esp32s3_wifi_mac_profile.h"
#include "mmio.h"
#include "task.h"
#if defined(WIFI_AP_LINK)
#include "wifi_ap.h"
#endif
#if defined(WIFI_STA_LINK)
#include "wifi_station.h"
#endif

/* APB clock/reset and RTC digital Wi-Fi power/isolation registers. */
#define WIFI_CLOCKS          0x60026014u
#define WIFI_RESET           0x60026018u
#define WIFI_CLOCK_MASK      0x00FB9FCFu
#define WIFI_UNUSED_CLOCKS   ((1u << 5) | (1u << 13))
#define WIFI_RESET_MASK      0x2a1fu
#define BT_UNUSED_RESETS     0x3e08u
#define RTC_DIG_POWER        0x60008090u
#define RTC_DIG_ISOLATION    0x60008094u
#define WIFI_FORCE_OFF       (1u << 17)
#define WIFI_FORCE_ISOLATED  (1u << 28)

/* ESP32-S3 receive-side MAC registers described in esp32sim's Wi-Fi notes. */
#define MAC_INIT             0x60033D14u
#define MAC_INIT_REQUEST     (1u << 1)
#define MAC_INIT_READY       (1u << 0)
#define MAC_RX_MODE          0x60033080u
#define MAC_RX_CONTROL       0x60033084u
#define MAC_RX_RELOAD        (1u << 0)
#define MAC_RX_ENABLE        (1u << 31)
#define MAC_RX_BASE          0x60033088u
#define MAC_RX_NEXT          0x6003308Cu
#define MAC_RX_LAST          0x60033090u
#define MAC_FILTER_CONTROL   0x60033C34u
#define MAC_FILTER_PROMISCUOUS (1u << 2)
#define MAC_EVENTS           0x60033C3Cu
#define MAC_EVENTS_CLEAR     0x60033C40u
#define MAC_RX_EVENTS        ((1u << 14) | (1u << 24))
#define MAC_DMA_ADDRESS_MASK 0x000FFFFFu
#define MAC_RX_BUFFER_LIMIT  0x60033C5Cu
#define MAC_RX_BUFFER_LAYOUT 0x60033C60u
#define MAC_RX_BUFFER_TIMING 0x60033C64u
/* Raw FE result register observed by esp32sim's S3 PHY bring-up study. */
#define FE_IQ_RESULT         0x60006174u
#define EFUSE_MAC_LAST       0x60007044u
#define EFUSE_MAC_FIRST      0x60007048u
#define MAC_BSSID_SLOT_0     0x60033000u
#define MAC_ADDR_SLOT_0      0x60033040u
#define MAC_ADDR_SLOT_1      0x60033048u

#define DMA_OWNER            (1u << 31)
#define DMA_HAS_DATA         (1u << 30)
#define DMA_LENGTH_SHIFT     12u
#define DMA_LENGTH_MASK      0xFFFu

enum {
#if defined(WIFI_AP_STA_LINK)
    RX_COUNT = 32,
#elif defined(WIFI_STA_LINK)
    RX_COUNT = 12,
#else
    RX_COUNT = 8,
#endif
    RX_BUFFER_BYTES = 2432,
    S3_RX_HEADER_BYTES = 48,
    S3_RX_SIG_LEN_OFFSET = 44,
    S3_RX_ERROR_OFFSET = 47,
    S3_RX_VALID = 0x80,
    FCS_BYTES = 4,
};

struct rx_descriptor {
    uint32_t control;
    uint32_t buffer;
    uint32_t next;
};

_Static_assert(sizeof(struct rx_descriptor) == 12, "ESP32-S3 DMA descriptor size");
_Static_assert(RX_BUFFER_BYTES <= DMA_LENGTH_MASK, "DMA buffer exceeds descriptor capacity");

static _Alignas(4) volatile struct rx_descriptor descriptors[RX_COUNT];
static _Alignas(4) uint8_t buffers[RX_COUNT][RX_BUFFER_BYTES];
static unsigned next_rx;
static bool receive_filter_ready;

static void io_barrier(void)
{
    __asm__ volatile ("memw" ::: "memory");
}

static void arm_rx_list(struct wifi_rx_status *status)
{
    next_rx = 0;
    for (unsigned i = 0; i < RX_COUNT; ++i) {
        descriptors[i].buffer = (uint32_t)(uintptr_t)buffers[i];
        descriptors[i].next = (uint32_t)(uintptr_t)&descriptors[(i + 1) % RX_COUNT];
        descriptors[i].control = DMA_OWNER |
                                 (RX_BUFFER_BYTES << DMA_LENGTH_SHIFT) |
                                 RX_BUFFER_BYTES;
    }
    io_barrier();
    status->expected_head = (uint32_t)(uintptr_t)descriptors & MAC_DMA_ADDRESS_MASK;
    MMIO32(MAC_RX_BASE) = status->expected_head;
    MMIO32(MAC_RX_CONTROL) |= MAC_RX_RELOAD;
    status->dma_head = MMIO32(MAC_RX_BASE) & MAC_DMA_ADDRESS_MASK;
    status->dma_next = MMIO32(MAC_RX_NEXT) & MAC_DMA_ADDRESS_MASK;
}

static bool decode_receive_buffer(const uint8_t *buffer, unsigned dma_length,
                                  struct wifi_beacon *beacon)
{
    if (dma_length < S3_RX_HEADER_BYTES || dma_length > RX_BUFFER_BYTES ||
        !(buffer[3] & S3_RX_VALID) || buffer[S3_RX_ERROR_OFFSET] != 0) {
        return false;
    }
    unsigned sig_length = buffer[S3_RX_SIG_LEN_OFFSET] |
                          ((buffer[S3_RX_SIG_LEN_OFFSET + 1] & 0x0fu) << 8);
    if (sig_length < FCS_BYTES) {
        return false;
    }
    unsigned payload = sig_length - FCS_BYTES;
    unsigned padded = (S3_RX_HEADER_BYTES + payload + 3u) & ~3u;
    const uint8_t *frame = buffer + S3_RX_HEADER_BYTES;
#if defined(WIFI_AP_LINK) || defined(WIFI_STA_LINK)
    if (dma_length == padded) {
#if defined(WIFI_AP_LINK)
        wifi_ap_received(frame, payload);
#endif
#if defined(WIFI_STA_LINK)
        wifi_station_received(frame, payload);
#endif
    }
#endif
    bool valid = dma_length == padded && wifi_beacon_decode_mpdu(frame, payload, beacon);
    if (valid) {
        beacon->rssi = (int8_t)buffer[0];
    }
    return valid;
}

static inline __attribute__((always_inline)) uint32_t extract_mac_byte(uint32_t word,
                                                                       unsigned shift)
{
    uint32_t byte;
    __asm__ ("extui %0, %1, %2, 8" : "=a"(byte) : "a"(word), "i"(shift));
    return byte;
}

static uint32_t pack_mac_low(uint32_t first, uint32_t last)
{
    return extract_mac_byte(first, 8) | (extract_mac_byte(first, 0) << 8) |
           (extract_mac_byte(last, 24) << 16) | (extract_mac_byte(last, 16) << 24);
}

static uint32_t pack_mac_high(uint32_t last)
{
    return extract_mac_byte(last, 8) | (extract_mac_byte(last, 0) << 8);
}

static void configure_receive_filter(void)
{
    uint32_t last = MMIO32(EFUSE_MAC_LAST);
    uint32_t first = MMIO32(EFUSE_MAC_FIRST) & 0xffffu;
    uint32_t wire_low = pack_mac_low(first, last);
    uint32_t wire_high = pack_mac_high(last);
    uint32_t second_last = last + 1u;
    uint32_t second_first = (first + (second_last == 0)) & 0xffffu;
    MMIO32(MAC_BSSID_SLOT_0) = wire_low;
    MMIO32(MAC_BSSID_SLOT_0 + 4) = wire_high;
    MMIO32(MAC_ADDR_SLOT_0) = wire_low;
    MMIO32(MAC_ADDR_SLOT_0 + 4) = wire_high;
    MMIO32(MAC_ADDR_SLOT_1) = pack_mac_low(second_first, second_last);
    MMIO32(MAC_ADDR_SLOT_1 + 4) = pack_mac_high(second_last);
    for (unsigned i = 0; i < sizeof(receive_mac_settings) / sizeof(receive_mac_settings[0]); ++i) {
        MMIO32(receive_mac_settings[i].reg) = receive_mac_settings[i].value;
    }
}

static uint32_t mac_low(const uint8_t mac[6])
{
    return (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) |
           ((uint32_t)mac[2] << 16) | ((uint32_t)mac[3] << 24);
}

void esp32s3_wifi_rx_set_interface(unsigned slot, const uint8_t address[6], const uint8_t bssid[6])
{
    uint32_t offset = slot * 8u;
    MMIO32(MAC_BSSID_SLOT_0 + offset) = mac_low(bssid);
    MMIO32(MAC_BSSID_SLOT_0 + offset + 4) = bssid[4] | ((uint32_t)bssid[5] << 8);
    MMIO32(MAC_BSSID_SLOT_0 + offset + 0x20) = 0xffffffffu;
    MMIO32(MAC_BSSID_SLOT_0 + offset + 0x24) = 0x1ffffu;
    MMIO32(MAC_ADDR_SLOT_0 + offset) = mac_low(address);
    MMIO32(MAC_ADDR_SLOT_0 + offset + 4) = address[4] | ((uint32_t)address[5] << 8);
    MMIO32(MAC_ADDR_SLOT_0 + offset + 0x20) = 0xffffffffu;
    MMIO32(MAC_ADDR_SLOT_0 + offset + 0x24) = 0x1ffffu;
}

bool esp32s3_wifi_rx_start(struct wifi_rx_status *status)
{
    *status = (struct wifi_rx_status){0};
    receive_filter_ready = false;
    MMIO32(WIFI_CLOCKS) = (MMIO32(WIFI_CLOCKS) & ~WIFI_UNUSED_CLOCKS) | WIFI_CLOCK_MASK;
    MMIO32(RTC_DIG_POWER) &= ~WIFI_FORCE_OFF;
    vTaskDelay(pdMS_TO_TICKS(10));
    MMIO32(WIFI_RESET) |= WIFI_RESET_MASK;
    io_barrier();
    MMIO32(WIFI_RESET) &= ~WIFI_RESET_MASK;
    MMIO32(WIFI_RESET) |= BT_UNUSED_RESETS;
    MMIO32(RTC_DIG_ISOLATION) &= ~WIFI_FORCE_ISOLATED;
    status->clocks = MMIO32(WIFI_CLOCKS);

    MMIO32(MAC_INIT) |= MAC_INIT_REQUEST;
    for (unsigned attempt = 0; attempt < 5; ++attempt) {
        status->mac_init = MMIO32(MAC_INIT);
        if (status->mac_init & MAC_INIT_READY) {
            /* Set the receive buffer controls before the first DMA handoff. */
            MMIO32(MAC_RX_BUFFER_LIMIT) =
                (MMIO32(MAC_RX_BUFFER_LIMIT) & ~MAC_DMA_ADDRESS_MASK) | (31u << 15);
            MMIO32(MAC_RX_BUFFER_LAYOUT) =
                (MMIO32(MAC_RX_BUFFER_LAYOUT) & ~MAC_DMA_ADDRESS_MASK) | (33u << 14);
            MMIO32(MAC_RX_BUFFER_TIMING) =
                (MMIO32(MAC_RX_BUFFER_TIMING) & MAC_DMA_ADDRESS_MASK) | (255u << 22);
            MMIO32(MAC_RX_MODE) &= ~0xffu;
            arm_rx_list(status);
            return status->dma_head == status->expected_head;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

void esp32s3_wifi_rx_enable(struct wifi_rx_status *status)
{
    if (!receive_filter_ready) {
        configure_receive_filter();
        receive_filter_ready = true;
    }
    status->dma_next = MMIO32(MAC_RX_NEXT) & MAC_DMA_ADDRESS_MASK;
    MMIO32(MAC_EVENTS_CLEAR) = MAC_RX_EVENTS;
    esp32s3_wifi_rx_set_promiscuous(true);
    MMIO32(MAC_RX_CONTROL) |= MAC_RX_ENABLE;
}

void esp32s3_wifi_rx_set_promiscuous(bool enabled)
{
    uint32_t filter = MMIO32(MAC_FILTER_CONTROL) & ~MAC_FILTER_PROMISCUOUS;
    MMIO32(MAC_FILTER_CONTROL) = filter | (enabled ? MAC_FILTER_PROMISCUOUS : 0);
}

void esp32s3_wifi_rx_disable(void)
{
    MMIO32(MAC_RX_CONTROL) &= ~MAC_RX_ENABLE;
}

bool esp32s3_wifi_rx_poll(struct wifi_rx_status *status, struct wifi_beacon *beacon)
{
    uint32_t control = descriptors[next_rx].control;
    if (!(control & DMA_HAS_DATA)) {
        return false;
    }

    io_barrier();
    unsigned length = (control >> DMA_LENGTH_SHIFT) & DMA_LENGTH_MASK;
    bool valid = decode_receive_buffer(buffers[next_rx], length, beacon);
    ++status->dma_completed;
    io_barrier();
    descriptors[next_rx].control = DMA_OWNER | (RX_BUFFER_BYTES << DMA_LENGTH_SHIFT) |
                                   RX_BUFFER_BYTES;
    next_rx = (next_rx + 1) % RX_COUNT;
    return valid;
}

void esp32s3_wifi_rx_observe(struct wifi_rx_observation *observation)
{
    observation->dma_next = MMIO32(MAC_RX_NEXT);
    observation->dma_last = MMIO32(MAC_RX_LAST);
    observation->rx_events = MMIO32(MAC_EVENTS) & MAC_RX_EVENTS;
    observation->fe_iq_result = MMIO32(FE_IQ_RESULT);
}
