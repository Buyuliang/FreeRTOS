#ifndef ESP32S3_WIFI_TX_H
#define ESP32S3_WIFI_TX_H

#include <stdbool.h>
#include <stdint.h>

enum wifi_tx_result { WIFI_TX_OK, WIFI_TX_UNCONFIRMED, WIFI_TX_TIMEOUT, WIFI_TX_ERROR, WIFI_TX_PENDING };

void esp32s3_wifi_station_address(uint8_t address[6]);
void esp32s3_wifi_station_auto_ack(void);
void esp32s3_wifi_packet_mode(void);
bool esp32s3_wifi_tx(const uint8_t *frame, unsigned bytes, const uint8_t bssid[6]);
bool esp32s3_wifi_ap_tx(const uint8_t *frame, unsigned bytes, const uint8_t bssid[6]);
enum { WIFI_AP_OFDM_6M = 1, WIFI_AP_OFDM_12M = 2 };
void esp32s3_wifi_ap_set_ofdm(unsigned rates);
#if defined(WIFI_AP_STA_LINK)
bool esp32s3_wifi_ap_data_retry(const uint8_t *frame, unsigned bytes, const uint8_t bssid[6]);
bool esp32s3_wifi_ap_tx_available(void);
bool esp32s3_wifi_ap_data_supported(const uint8_t *frame, unsigned bytes);
bool esp32s3_wifi_ap_data_start(const uint8_t *frame, unsigned bytes, const uint8_t bssid[6]);
bool esp32s3_wifi_ap_data_busy(void);
enum wifi_tx_result esp32s3_wifi_ap_data_poll(void);
#endif
#if defined(WIFI_STA_LINK)
enum wifi_station_data_attempt {
    WIFI_STA_SEND,
    WIFI_STA_RETRY_OFDM,
    WIFI_STA_RETRY_CCK,
    WIFI_STA_RETRY_OFDM_FINAL
};
bool esp32s3_wifi_station_data_start(const uint8_t *frame, unsigned bytes,
                                    enum wifi_station_data_attempt attempt);
enum wifi_tx_result esp32s3_wifi_station_data_poll(void);
bool esp32s3_wifi_station_data_busy(void);
void esp32s3_wifi_station_set_legacy_rates(bool supports_2m, bool supports_12m);
#endif

#if defined(WIFI_RATE_TEST) && defined(WIFI_STA_LINK)
struct wifi_tx_attempt_stats {
    unsigned confirmed;
    unsigned unconfirmed;
    unsigned timed_out;
    unsigned errors;
};

struct wifi_tx_stats {
    struct wifi_tx_attempt_stats first;
    struct wifi_tx_attempt_stats retry;
};

void esp32s3_wifi_reset_tx_stats(void);
const struct wifi_tx_stats *esp32s3_wifi_tx_stats(bool ap);
#endif

#endif
