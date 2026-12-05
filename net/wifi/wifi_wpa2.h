#ifndef WIFI_WPA2_H
#define WIFI_WPA2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { WIFI_WPA2_RSN_BYTES = 22, WIFI_WPA2_REPLY_BYTES = 121 };
extern const uint8_t wifi_wpa2_rsn_ie[WIFI_WPA2_RSN_BYTES];
void wifi_wpa2_derive_ptk(const uint8_t pmk[32], const uint8_t station[6],
                          const uint8_t bssid[6], const uint8_t snonce[32],
                          const uint8_t anonce[32], uint8_t ptk[48]);

void wifi_wpa2_begin(const uint8_t pmk[32], const uint8_t nonce[32],
                     const uint8_t station[6], const uint8_t bssid[6]);
unsigned wifi_wpa2_rx(const uint8_t *payload, unsigned size);
const uint8_t *wifi_wpa2_reply(unsigned *size, unsigned *message);
bool wifi_wpa2_has_reply(void);
bool wifi_wpa2_retry_m4(void);
const uint8_t *wifi_wpa2_pairwise_key(void);
bool wifi_wpa2_group_key(unsigned *revision, unsigned *index, const uint8_t **key,
                        const uint8_t **receive_pn);

#endif
