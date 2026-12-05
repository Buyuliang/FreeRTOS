#ifndef ESP32S3_WIFI_RX_H
#define ESP32S3_WIFI_RX_H

#include "wifi_beacon.h"

struct wifi_rx_status {
    uint32_t clocks;
    uint32_t mac_init;
    uint32_t dma_head;
    uint32_t dma_next;
    uint32_t expected_head;
    uint32_t dma_completed;
};

struct wifi_rx_observation {
    uint32_t dma_next;
    uint32_t dma_last;
    uint32_t rx_events;
    uint32_t fe_iq_result;
};

/* Prepare the MAC and its RX ring before enabling the radio PHY. */
bool esp32s3_wifi_rx_start(struct wifi_rx_status *status);
void esp32s3_wifi_rx_enable(struct wifi_rx_status *status);
void esp32s3_wifi_rx_disable(void);
void esp32s3_wifi_rx_set_promiscuous(bool enabled);
void esp32s3_wifi_rx_set_interface(unsigned slot, const uint8_t address[6], const uint8_t bssid[6]);
bool esp32s3_wifi_rx_poll(struct wifi_rx_status *status, struct wifi_beacon *beacon);
void esp32s3_wifi_rx_observe(struct wifi_rx_observation *observation);

#endif
