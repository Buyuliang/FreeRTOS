#ifndef WIFI_SHA1_H
#define WIFI_SHA1_H

#include <stddef.h>
#include <stdint.h>

void wifi_hmac_sha1(const uint8_t *key, size_t key_size, const uint8_t *data,
                    size_t size, uint8_t digest[20]);

#endif
