#ifndef WIFI_CCMP_H
#define WIFI_CCMP_H

#include "wifi_aes.h"

enum { WIFI_CCMP_OVERHEAD = 16, WIFI_CCMP_PN_BYTES = 6 };

struct wifi_ccmp_key {
    struct wifi_aes128 aes;
    uint8_t tx_pn[WIFI_CCMP_PN_BYTES];
    uint8_t rx_pn[17][WIFI_CCMP_PN_BYTES];
    unsigned index;
    bool active;
#if defined(WIFI_RATE_TEST) && defined(WIFI_STA_LINK)
    unsigned replay_rejected;
    unsigned mic_rejected;
#endif
};

void wifi_ccmp_set_key(struct wifi_ccmp_key *key, const uint8_t bytes[16],
                       unsigned index, const uint8_t *receive_pn);
unsigned wifi_ccmp_encrypt(struct wifi_ccmp_key *key, uint8_t *frame,
                           unsigned header_size, unsigned payload_size, unsigned capacity);
unsigned wifi_ccmp_decrypt(struct wifi_ccmp_key *key, const uint8_t *frame,
                           unsigned frame_size, uint8_t *plain, unsigned capacity);
unsigned wifi_ccmp_key_index(const uint8_t *frame, unsigned frame_size);

#endif
