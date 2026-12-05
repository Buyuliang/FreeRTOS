#ifndef WIFI_AES_H
#define WIFI_AES_H

#include <stdbool.h>
#include <stdint.h>

struct wifi_aes128 {
    uint8_t round_keys[176];
};

void wifi_aes128_init(struct wifi_aes128 *aes, const uint8_t key[16]);
void wifi_aes128_encrypt(const struct wifi_aes128 *aes, uint8_t block[16]);
void wifi_aes128_ccmp_encrypt(const struct wifi_aes128 *aes, uint8_t block[16]);
bool wifi_aes128_unwrap(const uint8_t key[16], const uint8_t *wrapped,
                       unsigned size, uint8_t *plain);
bool wifi_aes128_wrap(const uint8_t key[16], const uint8_t *plain,
                     unsigned size, uint8_t *wrapped);

#endif
