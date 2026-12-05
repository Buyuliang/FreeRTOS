#ifndef WIFI_WPA2_AP_H
#define WIFI_WPA2_AP_H

#include <stdint.h>

enum wifi_ap_key_state { WIFI_AP_KEY_IDLE, WIFI_AP_KEY_M1, WIFI_AP_KEY_M3, WIFI_AP_KEY_READY };

struct wifi_wpa2_ap {
    const uint8_t *pmk;
    const uint8_t *gtk;
    uint8_t anonce[32];
    uint8_t ptk[48];
    uint8_t station[6];
    uint8_t bssid[6];
    uint32_t replay;
    enum wifi_ap_key_state state;
};

void wifi_wpa2_ap_start(struct wifi_wpa2_ap *peer, const uint8_t pmk[32], const uint8_t gtk[16],
                        const uint8_t nonce[32], const uint8_t station[6], const uint8_t bssid[6],
                        uint32_t replay);
unsigned wifi_wpa2_ap_output(const struct wifi_wpa2_ap *peer, uint8_t *frame);
void wifi_wpa2_ap_input(struct wifi_wpa2_ap *peer, const uint8_t *frame, unsigned size);

#endif
