#include "wifi_rx_probe.h"

#include "FreeRTOS.h"
#include "board.h"
#include "esp32s3_wifi_phy.h"
#include "esp32s3_wifi_rx.h"
#include "task.h"
#include "uart0.h"

static StackType_t probe_stack[512];
static StaticTask_t probe_task;
static uint8_t seen_bssids[64][6];
static unsigned seen_count;

static void put_hex(uint32_t value, unsigned digits)
{
    static const char hex[] = "0123456789abcdef";
    char text[9];
    text[digits] = '\0';
    while (digits) {
        text[--digits] = hex[value & 15u];
        value >>= 4;
    }
    uart0_puts(text);
}

static void put_decimal(int value)
{
    char text[12];
    char *first = text + sizeof(text) - 1;
    *first = '\0';
    unsigned magnitude = value < 0 ? 0u - (unsigned)value : (unsigned)value;
    do {
        *--first = '0' + magnitude % 10u;
        magnitude /= 10u;
    } while (magnitude != 0);
    if (value < 0) {
        *--first = '-';
    }
    uart0_puts(first);
}

static void report_status(const struct wifi_rx_status *status)
{
    uart0_puts("wifi-rx clocks=0x");
    put_hex(status->clocks, 8);
    uart0_puts(" MAC_INIT=0x");
    put_hex(status->mac_init, 8);
    uart0_puts(" DMA_HEAD=0x");
    put_hex(status->dma_head, 8);
    uart0_puts(" DMA_NEXT=0x");
    put_hex(status->dma_next, 8);
    uart0_puts(" expected=0x");
    put_hex(status->expected_head, 8);
    uart0_puts("\r\n");
}

static bool prepare_bbpll(void)
{
    static const char *const outcomes[] = {
        [WIFI_BBPLL_BUS_TIMEOUT] = "bus-timeout",
        [WIFI_BBPLL_CAL_TIMEOUT] = "cal-timeout",
        [WIFI_BBPLL_UNLOCKED] = "unlocked",
        [WIFI_BBPLL_READY] = "locked",
    };
    struct wifi_bbpll_status status;
    enum wifi_bbpll_result result = esp32s3_wifi_bbpll_prepare(&status);
    uart0_puts("wifi-phy BBPLL=");
    uart0_puts(outcomes[result]);
    uart0_puts(" MODE=0x");
    put_hex(status.mode, 2);
    uart0_puts(" STATUS=0x");
    put_hex(status.pll_status, 2);
    uart0_puts(" ANA_CTRL=0x");
    put_hex(status.analog_control, 8);
    uart0_puts("\r\n");
    return result == WIFI_BBPLL_READY;
}

static bool try_rfpll_channel(unsigned channel)
{
    static const char *const outcomes[] = {
        [WIFI_RFPLL_INVALID_CHANNEL] = "invalid-channel",
        [WIFI_RFPLL_BUS_ERROR] = "bus-error",
        [WIFI_RFPLL_CAL_TIMEOUT] = "cal-timeout",
        [WIFI_RFPLL_CAL_DONE] = "cal-done",
    };
    struct wifi_rfpll_status status;
    enum wifi_rfpll_result result = esp32s3_wifi_rfpll_tune(channel, &status);
    uart0_puts("wifi-phy RFPLL=");
    uart0_puts(outcomes[result]);
    uart0_puts(" CHANNEL=0x");
    put_hex(channel, 2);
    uart0_puts(" SDM=0x");
    put_hex(status.integer_divider, 2);
    put_hex(status.fraction_high, 2);
    put_hex(status.fraction_low, 2);
    uart0_puts(" CAL=0x");
    put_hex(status.calibration, 2);
    uart0_puts("\r\n");
    return result == WIFI_RFPLL_CAL_DONE;
}

static void report_iq_samples(bool divided_clock)
{
    struct wifi_iq_observation iq;
    bool sampled = esp32s3_wifi_phy_probe_samples(divided_clock, &iq);
    uart0_puts(divided_clock ? "wifi-phy IQ16 " : "wifi-phy IQ80 ");
    uart0_puts(sampled ? "dump-ready" : "dump-timeout");
    uart0_puts(" written=0x");
    put_hex(iq.written, 3);
    uart0_puts(" varying=0x");
    put_hex(iq.varying, 3);
    uart0_puts(" first=0x");
    put_hex(iq.first, 8);
    uart0_puts(" PBUS_RX=0x");
    put_hex(iq.pbus_rx, 8);
    uart0_puts("\r\n");
}

static bool probe_phy_receive(void)
{
    if (!esp32s3_wifi_phy_rx_enable()) {
        uart0_puts("wifi-phy RX front end configuration timeout\r\n");
        return false;
    }
    uart0_puts("wifi-phy RX front end configured\r\n");

    uint16_t noise;
    bool measured = esp32s3_wifi_phy_measure_noise(&noise);
    uart0_puts(measured ? "wifi-phy NRX noise-ready raw=0x" : "wifi-phy NRX noise-timeout raw=0x");
    put_hex(noise, 3);
    uart0_puts("\r\n");

    report_iq_samples(true);
    report_iq_samples(false);
    esp32s3_wifi_phy_use_packet_rx();
    return true;
}

static void report_observation(unsigned channel)
{
    struct wifi_rx_observation observation;
    esp32s3_wifi_rx_observe(&observation);
    uart0_puts("wifi-rx CHANNEL=0x");
    put_hex(channel, 2);
    uart0_puts(" DMA_NEXT=0x");
    put_hex(observation.dma_next, 8);
    uart0_puts(" DMA_LAST=0x");
    put_hex(observation.dma_last, 8);
    uart0_puts(" RX_EVENTS=0x");
    put_hex(observation.rx_events, 8);
    uart0_puts(" FE_IQ_RESULT=0x");
    put_hex(observation.fe_iq_result, 8);
    uart0_puts("\r\n");
}

static void report_beacon(const struct wifi_beacon *beacon)
{
    for (unsigned i = 0; i < seen_count; ++i) {
        unsigned j = 0;
        while (j < sizeof(beacon->bssid) && seen_bssids[i][j] == beacon->bssid[j]) {
            ++j;
        }
        if (j == sizeof(beacon->bssid)) {
            return;
        }
    }
    if (seen_count < sizeof(seen_bssids) / sizeof(seen_bssids[0])) {
        for (unsigned i = 0; i < sizeof(beacon->bssid); ++i) {
            seen_bssids[seen_count][i] = beacon->bssid[i];
        }
        ++seen_count;
    }
    char ssid[WIFI_SSID_MAX + 1];
    for (unsigned i = 0; i < beacon->ssid_length; ++i) {
        uint8_t byte = beacon->ssid[i];
        ssid[i] = byte >= 0x20 && byte <= 0x7e ? (char)byte : '.';
    }
    ssid[beacon->ssid_length] = '\0';

    uart0_puts("wifi-rx beacon BSSID=");
    put_hex(beacon->bssid[0], 2);
    for (unsigned i = 1; i < sizeof(beacon->bssid); ++i) {
        uart0_puts(":");
        put_hex(beacon->bssid[i], 2);
    }
    uart0_puts(" SSID=");
    uart0_puts(beacon->ssid_length ? ssid : "<hidden>");
    uart0_puts(" channel=");
    put_decimal(beacon->channel);
    uart0_puts(" RSSI(raw)=");
    put_decimal(beacon->rssi);
    if (beacon->rsn) {
        uart0_puts(" RSN");
        if (beacon->akm & WIFI_BEACON_AKM_PSK) {
            uart0_puts("/PSK");
        }
        if (beacon->akm & WIFI_BEACON_AKM_SAE) {
            uart0_puts("/SAE");
        }
        if (beacon->akm & WIFI_BEACON_AKM_EAP) {
            uart0_puts("/802.1X");
        }
    } else {
        uart0_puts(beacon->privacy ? " privacy" : " open");
    }
    uart0_puts("\r\n");
}

static unsigned listen_on_channel(struct wifi_rx_status *status, unsigned channel)
{
    esp32s3_wifi_rx_enable(status);
    unsigned accepted = 0;
    TickType_t start = xTaskGetTickCount();
    do {
        for (unsigned i = 0; i < 4; ++i) {
            struct wifi_beacon beacon;
            unsigned completed = status->dma_completed;
            if (esp32s3_wifi_rx_poll(status, &beacon)) {
                report_beacon(&beacon);
                ++accepted;
            }
            if (status->dma_completed == completed) {
                break;
            }
        }
        vTaskDelay(1);
    } while (xTaskGetTickCount() - start < pdMS_TO_TICKS(1000));
    report_observation(channel);
    esp32s3_wifi_rx_disable();
    vTaskDelay(1);
    return accepted;
}

static void probe(void *arg)
{
    (void)arg;
    struct wifi_rx_status status;
    unsigned accepted = 0;

    uart0_puts("wifi-rx starting AP receive diagnostics\r\n");
    bool bbpll_ready = prepare_bbpll();
    if (bbpll_ready) {
        taskENTER_CRITICAL();
        board_use_pll();
        port_update_tick_clock();
        taskEXIT_CRITICAL();
        uart0_puts("wifi-phy APB clock source is PLL\r\n");
    }
    bool dma_armed = esp32s3_wifi_rx_start(&status);
    report_status(&status);
    uart0_puts(dma_armed ? "wifi-rx DMA list armed\r\n" : "wifi-rx DMA list unavailable\r\n");

    if (dma_armed && bbpll_ready) {
        bool measured_phy = false;
        for (unsigned channel = 1; channel <= 13; ++channel) {
            if (!try_rfpll_channel(channel) && !try_rfpll_channel(channel)) {
                continue;
            }
            if (!measured_phy) {
                measured_phy = probe_phy_receive();
                if (!measured_phy) {
                    continue;
                }
            }
            accepted += listen_on_channel(&status, channel);
        }
    }

    uart0_puts("wifi-rx DMA completions=0x");
    put_hex(status.dma_completed, 8);
    uart0_puts(" valid beacons=0x");
    put_hex(accepted, 8);
    uart0_puts(" unique BSSIDs=");
    put_decimal((int)seen_count);
    uart0_puts("\r\n");
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

void wifi_rx_probe_create(void)
{
    TaskHandle_t handle = xTaskCreateStatic(probe, "wifi-rx", 512, NULL, 1,
                                           probe_stack, &probe_task);
    configASSERT(handle != NULL);
}
