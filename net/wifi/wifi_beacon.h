#ifndef WIFI_BEACON_H
#define WIFI_BEACON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { WIFI_SSID_MAX = 32 };

enum wifi_beacon_akm {
    WIFI_BEACON_AKM_EAP = 1u << 0,
    WIFI_BEACON_AKM_PSK = 1u << 1,
    WIFI_BEACON_AKM_SAE = 1u << 2,
};

struct wifi_beacon {
    uint8_t bssid[6];
    uint8_t ssid[WIFI_SSID_MAX];
    uint8_t ssid_length;
    uint8_t channel;
    int8_t rssi;
    uint8_t akm;
    bool rsn;
    bool privacy;
};

/* Input is an 802.11 MPDU followed by its four-byte FCS. */
bool wifi_beacon_decode(const uint8_t *frame, size_t length, struct wifi_beacon *beacon);
/* Input is an MPDU whose FCS was already checked and removed by the receiver. */
bool wifi_beacon_decode_mpdu(const uint8_t *frame, size_t length, struct wifi_beacon *beacon);

#endif
