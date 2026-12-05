#include "wifi_ipv4.h"

#if defined(WIFI_RATE_TEST)
#include "FreeRTOS.h"
#include "task.h"
#endif

enum {
    IP_HEADER = 20, UDP_HEADER = 8, BOOTP_OPTIONS = 240, BOOTP_BYTES = 300,
    DHCP_COOKIE = 236, DHCP_CLIENT = 68, DHCP_SERVER = 67,
    DHCP_DISCOVER = 1, DHCP_OFFER = 2, DHCP_REQUEST = 3, DHCP_ACK = 5, DHCP_NAK = 6,
};

static const uint8_t broadcast_mac[] = {255, 255, 255, 255, 255, 255};
static const uint8_t broadcast_ip[] = {255, 255, 255, 255};
static const uint8_t zero_ip[] = {0, 0, 0, 0};
static const uint8_t cookie[] = {99, 130, 83, 99};

static void copy(uint8_t *out, const uint8_t *in, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) {
        out[i] = in[i];
    }
}

static bool equal(const uint8_t *a, const uint8_t *b, unsigned length)
{
    for (unsigned i = 0; i < length; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static void clear(uint8_t *packet, unsigned length)
{
    for (unsigned i = 0; i < length; ++i) {
        packet[i] = 0;
    }
}

static void write16(uint8_t *bytes, unsigned value)
{
    bytes[0] = value >> 8;
    bytes[1] = value;
}

static unsigned read16(const uint8_t *bytes)
{
    return ((unsigned)bytes[0] << 8) | bytes[1];
}

static uint32_t read32(const volatile uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) | bytes[3];
}

static unsigned checksum(const uint8_t *data, unsigned size)
{
    unsigned add = 0;
    for (unsigned i = 0; i + 1 < size; i += 2) {
        add += read16(data + i);
    }
    if (size & 1u) {
        add += (unsigned)data[size - 1] << 8;
    }
    while (add >> 16) {
        add = (add & 0xffffu) + (add >> 16);
    }
    return add ^ 0xffffu;
}

static void ipv4_header(uint8_t *packet, unsigned size, unsigned protocol,
                        const uint8_t *source, const uint8_t *destination)
{
    clear(packet, IP_HEADER);
    packet[0] = 0x45;
    write16(packet + 2, size);
    packet[8] = 64;
    packet[9] = protocol;
    copy(packet + 12, source, 4);
    copy(packet + 16, destination, 4);
    write16(packet + 10, checksum(packet, IP_HEADER));
}

static unsigned dhcp_packet(const struct wifi_ipv4 *client, uint8_t *packet)
{
    enum { BYTES = IP_HEADER + UDP_HEADER + BOOTP_BYTES };
    bool selecting = client->phase == WIFI_DHCP_REQUEST;
    clear(packet, BYTES);
    ipv4_header(packet, BYTES, 17, zero_ip, broadcast_ip);
    uint8_t *udp = packet + IP_HEADER;
    write16(udp, DHCP_CLIENT);
    write16(udp + 2, DHCP_SERVER);
    write16(udp + 4, UDP_HEADER + BOOTP_BYTES);
    uint8_t *bootp = udp + UDP_HEADER;
    bootp[0] = 1;
    bootp[1] = 1;
    bootp[2] = 6;
    copy(bootp + 4, client->xid, 4);
    write16(bootp + 10, 0x8000u);
    copy(bootp + 28, client->mac, 6);
    copy(bootp + DHCP_COOKIE, cookie, sizeof(cookie));

    uint8_t *option = bootp + BOOTP_OPTIONS;
    *option++ = 53;
    *option++ = 1;
    *option++ = selecting ? DHCP_REQUEST : DHCP_DISCOVER;
    *option++ = 61;
    *option++ = 7;
    *option++ = 1;
    copy(option, client->mac, 6);
    option += 6;
    if (selecting) {
        *option++ = 50;
        *option++ = 4;
        copy(option, client->ip, 4);
        option += 4;
        *option++ = 54;
        *option++ = 4;
        copy(option, client->server, 4);
        option += 4;
    }
    *option++ = 55;
    *option++ = 3;
    *option++ = 1;
    *option++ = 3;
    *option++ = 51;
    *option = 255;
    return BYTES;
}

static void dhcp_input(struct wifi_ipv4 *client, const uint8_t *data, unsigned size)
{
    if ((client->phase != WIFI_DHCP_DISCOVER && client->phase != WIFI_DHCP_REQUEST) ||
        size < BOOTP_OPTIONS + 1 || data[0] != 2 || data[1] != 1 || data[2] != 6 ||
        !equal(data + 4, client->xid, 4) || !equal(data + 28, client->mac, 6) ||
        !equal(data + DHCP_COOKIE, cookie, sizeof(cookie))) {
        return;
    }
    unsigned message = 0;
    const uint8_t *server = 0;
    const uint8_t *router = 0;
    uint32_t lifetime = 0;
    bool end = false;
    for (unsigned offset = BOOTP_OPTIONS; offset < size;) {
        unsigned type = data[offset++];
        if (type == 255) {
            end = true;
            break;
        }
        if (!type) {
            continue;
        }
        if (offset >= size) {
            return;
        }
        unsigned length = data[offset++];
        if (length > size - offset) {
            return;
        }
        const uint8_t *value = data + offset;
        if (type == 53 && length == 1) {
            message = value[0];
        } else if (type == 54 && length == 4) {
            server = value;
        } else if (type == 3 && length >= 4 && length % 4 == 0) {
            router = value;
        } else if (type == 51 && length == 4) {
            lifetime = read32(value);
        }
        offset += length;
    }
    if (!end || !server) {
        return;
    }
    if (message == DHCP_OFFER && client->phase == WIFI_DHCP_DISCOVER &&
        !equal(data + 16, zero_ip, 4)) {
        copy(client->ip, data + 16, 4);
        copy(client->server, server, 4);
        client->phase = WIFI_DHCP_REQUEST;
    } else if (client->phase == WIFI_DHCP_REQUEST && equal(client->server, server, 4)) {
        if (message == DHCP_ACK && equal(client->ip, data + 16, 4) && lifetime) {
            if (router) {
                copy(client->router, router, 4);
            }
            client->lease_seconds = lifetime;
            client->lease_valid = true;
            client->phase = router ? WIFI_GATEWAY_ARP : WIFI_IPV4_READY;
        } else if (message == DHCP_NAK) {
            wifi_ipv4_init(client, client->mac, client->xid);
        }
    }
}

static void arp_header(const struct wifi_ipv4 *client, uint8_t *arp, unsigned op)
{
    clear(arp, 28);
    write16(arp, 1);
    write16(arp + 2, WIFI_ETH_IPV4);
    arp[4] = 6;
    arp[5] = 4;
    write16(arp + 6, op);
    copy(arp + 8, client->mac, 6);
    copy(arp + 14, client->ip, 4);
}

static void arp_input(struct wifi_ipv4 *client, const uint8_t *arp, unsigned size)
{
    if (!client->lease_valid || size < 28 || read16(arp) != 1 ||
        read16(arp + 2) != WIFI_ETH_IPV4 || arp[4] != 6 || arp[5] != 4 ||
        (arp[8] & 1u) || !equal(arp + 24, client->ip, 4)) {
        return;
    }
    unsigned op = read16(arp + 6);
    if (op == 2 && client->phase == WIFI_GATEWAY_ARP && equal(arp + 14, client->router, 4) &&
        equal(arp + 18, client->mac, 6)) {
        copy(client->router_mac, arp + 8, 6);
        client->gateway_seen = true;
        client->phase = WIFI_GATEWAY_PING;
    } else if (op == 1) {
        arp_header(client, client->arp_reply, 2);
        copy(client->arp_reply + 18, arp + 8, 6);
        copy(client->arp_reply + 24, arp + 14, 4);
        client->arp_pending = true;
    }
}

static unsigned ping_packet(const struct wifi_ipv4 *client, uint8_t *packet)
{
    enum { ICMP_BYTES = 12 };
    ipv4_header(packet, IP_HEADER + ICMP_BYTES, 1, client->ip, client->router);
    uint8_t *icmp = packet + IP_HEADER;
    clear(icmp, ICMP_BYTES);
    icmp[0] = 8;
    copy(icmp + 4, client->xid, 2);
    write16(icmp + 6, 1);
    copy(icmp + 8, client->xid, 4);
    write16(icmp + 2, checksum(icmp, ICMP_BYTES));
    return IP_HEADER + ICMP_BYTES;
}

#if defined(WIFI_RATE_TEST)
void wifi_ipv4_rate_begin(struct wifi_ipv4 *client)
{
    client->rate_id = (client->rate_id + 1u) & 0xffffu;
    client->rate_sent = 0;
    client->rate_received = 0;
    clear(client->rate_seen, sizeof(client->rate_seen));
}

unsigned wifi_ipv4_rate_output(struct wifi_ipv4 *client, uint8_t destination[6],
                              uint8_t packet[WIFI_IPV4_PACKET_BYTES])
{
    enum { ICMP_BYTES = 8 + WIFI_RATE_PAYLOAD };
    if (client->rate_sent == WIFI_RATE_CAPACITY) {
        return 0;
    }
    copy(destination, client->router_mac, 6);
    ipv4_header(packet, IP_HEADER + ICMP_BYTES, 1, client->ip, client->router);
    uint8_t *icmp = packet + IP_HEADER;
    clear(icmp, ICMP_BYTES);
    icmp[0] = 8;
    write16(icmp + 4, client->rate_id);
    write16(icmp + 6, client->rate_sent++);
    copy(icmp + 8, client->xid, sizeof(client->xid));
    unsigned stamp = xTaskGetTickCount();
    for (unsigned i = 0; i < 4; ++i) {
        icmp[12 + i] = stamp >> (24u - 8u * i);
    }
    write16(icmp + 2, checksum(icmp, ICMP_BYTES));
    return IP_HEADER + ICMP_BYTES;
}

static void rate_input(struct wifi_ipv4 *client, const uint8_t *icmp, unsigned size)
{
    if (size != 8 + WIFI_RATE_PAYLOAD || icmp[0] || icmp[1] ||
        read16(icmp + 4) != client->rate_id || !equal(icmp + 8, client->xid, 4) ||
        checksum(icmp, size)) {
        return;
    }
    unsigned seq = read16(icmp + 6);
    if (seq < client->rate_sent && !(client->rate_seen[seq / 8] & (1u << (seq % 8)))) {
        unsigned elapsed = xTaskGetTickCount() - read32(icmp + 12);
        client->rate_rtt_ms[client->rate_received] = elapsed > UINT16_MAX ? UINT16_MAX : elapsed;
        client->rate_seen[seq / 8] |= 1u << (seq % 8);
        ++client->rate_received;
    }
}

unsigned wifi_ipv4_rate_p95(const struct wifi_ipv4 *client)
{
    unsigned rank = (client->rate_received * 95u + 99u) / 100u;
    unsigned low = 0;
    unsigned high = UINT16_MAX;
    while (low < high) {
        unsigned middle = (low + high) / 2u;
        unsigned count = 0;
        for (unsigned i = 0; i < client->rate_received; ++i) {
            count += client->rate_rtt_ms[i] <= middle;
        }
        if (count >= rank) {
            high = middle;
        } else {
            low = middle + 1u;
        }
    }
    return low;
}
#endif

void wifi_ipv4_init(struct wifi_ipv4 *client, const uint8_t mac[6], const uint8_t xid[4])
{
    copy(client->mac, mac, 6);
    copy(client->xid, xid, 4);
    client->phase = WIFI_DHCP_DISCOVER;
    client->lease_seconds = 0;
    client->lease_valid = false;
    client->gateway_seen = false;
    client->ping_reply = false;
    client->arp_pending = false;
}

void wifi_ipv4_input(struct wifi_ipv4 *client, unsigned type, const uint8_t *data, unsigned size)
{
    if (type == WIFI_ETH_ARP) {
        arp_input(client, data, size);
        return;
    }
    if (type != WIFI_ETH_IPV4 || size < IP_HEADER || data[0] >> 4 != 4) {
        return;
    }
    unsigned header = (data[0] & 15u) * 4;
    unsigned length = read16(data + 2);
    if (header < IP_HEADER || header > length || length > size ||
        (read16(data + 6) & 0x3fffu) || checksum(data, header) != 0) {
        return;
    }
    const uint8_t *payload = data + header;
    unsigned available = length - header;
    if (data[9] == 17 && available >= UDP_HEADER &&
        read16(payload) == DHCP_SERVER && read16(payload + 2) == DHCP_CLIENT) {
        unsigned udp_length = read16(payload + 4);
        if (udp_length >= UDP_HEADER && udp_length <= available) {
            dhcp_input(client, payload + UDP_HEADER, udp_length - UDP_HEADER);
        }
    } else if (data[9] == 1 && client->phase == WIFI_GATEWAY_PING && available == 12 &&
               payload[0] == 0 && payload[1] == 0 && equal(data + 12, client->router, 4) &&
               equal(data + 16, client->ip, 4) && equal(payload + 4, client->xid, 2) &&
               read16(payload + 6) == 1 && equal(payload + 8, client->xid, 4) &&
               checksum(payload, available) == 0) {
        client->ping_reply = true;
        client->phase = WIFI_IPV4_READY;
    }
#if defined(WIFI_RATE_TEST)
    else if (data[9] == 1 && client->phase == WIFI_IPV4_READY &&
             equal(data + 12, client->router, 4) && equal(data + 16, client->ip, 4)) {
        rate_input(client, payload, available);
    }
#endif
}

unsigned wifi_ipv4_output(struct wifi_ipv4 *client, unsigned *type, uint8_t destination[6],
                          uint8_t packet[WIFI_IPV4_PACKET_BYTES])
{
    if (client->arp_pending) {
        *type = WIFI_ETH_ARP;
        copy(destination, client->arp_reply + 18, 6);
        copy(packet, client->arp_reply, sizeof(client->arp_reply));
        client->arp_pending = false;
        return sizeof(client->arp_reply);
    }
    switch (client->phase) {
    case WIFI_DHCP_DISCOVER:
    case WIFI_DHCP_REQUEST:
        *type = WIFI_ETH_IPV4;
        copy(destination, broadcast_mac, sizeof(broadcast_mac));
        return dhcp_packet(client, packet);
    case WIFI_GATEWAY_ARP:
        *type = WIFI_ETH_ARP;
        copy(destination, broadcast_mac, sizeof(broadcast_mac));
        arp_header(client, packet, 1);
        copy(packet + 24, client->router, 4);
        return 28;
    case WIFI_GATEWAY_PING:
        *type = WIFI_ETH_IPV4;
        copy(destination, client->router_mac, 6);
        return ping_packet(client, packet);
    default:
        return 0;
    }
}
