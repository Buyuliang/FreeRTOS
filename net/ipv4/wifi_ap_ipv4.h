#ifndef WIFI_AP_IPV4_H
#define WIFI_AP_IPV4_H

#include <stdint.h>

enum { WIFI_AP_IPV4_PACKET = 328 };

unsigned wifi_ap_ipv4_reply(unsigned type, const uint8_t *packet, unsigned size,
                            const uint8_t ap[6], const uint8_t station[6],
                            uint8_t reply[WIFI_AP_IPV4_PACKET]);

#endif
