#ifndef WIFI_IPV4_H
#define WIFI_IPV4_H

#include <stdbool.h>
#include <stdint.h>

enum { WIFI_IPV4_PACKET_BYTES = 328, WIFI_ETH_IPV4 = 0x0800, WIFI_ETH_ARP = 0x0806 };

#if defined(WIFI_RATE_TEST)
enum { WIFI_RATE_PAYLOAD = 300, WIFI_RATE_CAPACITY = 2048 };
#endif

enum wifi_ipv4_phase {
    WIFI_DHCP_DISCOVER,
    WIFI_DHCP_REQUEST,
    WIFI_GATEWAY_ARP,
    WIFI_GATEWAY_PING,
    WIFI_IPV4_READY,
};

struct wifi_ipv4 {
    uint8_t mac[6];
    uint8_t xid[4];
    uint8_t ip[4];
    uint8_t server[4];
    uint8_t router[4];
    uint8_t router_mac[6];
    uint8_t arp_reply[28];
    uint32_t lease_seconds;
    enum wifi_ipv4_phase phase;
    bool lease_valid;
    bool gateway_seen;
    bool ping_reply;
    bool arp_pending;
#if defined(WIFI_RATE_TEST)
    unsigned rate_id;
    unsigned rate_sent;
    unsigned rate_received;
    uint8_t rate_seen[WIFI_RATE_CAPACITY / 8];
    uint16_t rate_rtt_ms[WIFI_RATE_CAPACITY];
#endif
};

void wifi_ipv4_init(struct wifi_ipv4 *client, const uint8_t mac[6], const uint8_t xid[4]);
void wifi_ipv4_input(struct wifi_ipv4 *client, unsigned type, const uint8_t *data, unsigned bytes);
unsigned wifi_ipv4_output(struct wifi_ipv4 *client, unsigned *type, uint8_t destination[6],
                          uint8_t packet[WIFI_IPV4_PACKET_BYTES]);
#if defined(WIFI_RATE_TEST)
void wifi_ipv4_rate_begin(struct wifi_ipv4 *client);
unsigned wifi_ipv4_rate_output(struct wifi_ipv4 *client, uint8_t destination[6],
                              uint8_t packet[WIFI_IPV4_PACKET_BYTES]);
unsigned wifi_ipv4_rate_p95(const struct wifi_ipv4 *client);
#endif

#endif
