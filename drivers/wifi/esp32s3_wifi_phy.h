#ifndef ESP32S3_WIFI_PHY_H
#define ESP32S3_WIFI_PHY_H

#include <stdbool.h>
#include <stdint.h>

enum wifi_bbpll_result {
    WIFI_BBPLL_BUS_TIMEOUT,
    WIFI_BBPLL_CAL_TIMEOUT,
    WIFI_BBPLL_UNLOCKED,
    WIFI_BBPLL_READY,
};

struct wifi_bbpll_status {
    uint32_t analog_control;
    uint8_t mode;
    uint8_t pll_status;
};

enum wifi_rfpll_result {
    WIFI_RFPLL_INVALID_CHANNEL,
    WIFI_RFPLL_BUS_ERROR,
    WIFI_RFPLL_CAL_TIMEOUT,
    WIFI_RFPLL_CAL_DONE,
};

struct wifi_rfpll_status {
    uint8_t integer_divider;
    uint8_t fraction_high;
    uint8_t fraction_low;
    uint8_t calibration;
};

enum wifi_bbpll_result esp32s3_wifi_bbpll_prepare(struct wifi_bbpll_status *status);
enum wifi_rfpll_result esp32s3_wifi_rfpll_tune(unsigned channel,
                                              struct wifi_rfpll_status *status);
bool esp32s3_wifi_phy_rx_enable(void);
void esp32s3_wifi_phy_use_packet_rx(void);
bool esp32s3_wifi_phy_measure_noise(uint16_t *raw);
struct wifi_iq_observation {
    uint32_t first;
    uint32_t pbus_rx;
    unsigned written;
    unsigned varying;
};

bool esp32s3_wifi_phy_probe_samples(bool divided_clock, struct wifi_iq_observation *observation);

#endif
