#include "wifi_ap_ipv4.h"
#include "uart0.h"

#include <stdbool.h>

enum { IP_HEADER = 20, UDP_HEADER = 8, BOOTP_OPTIONS = 240, BOOTP_BYTES = 300 };
static const uint8_t ap_ip[] = {192, 168, 4, 1};
static const uint8_t station_ip[] = {192, 168, 4, 2};
static const uint8_t broadcast[] = {255, 255, 255, 255};
static const uint8_t cookie[] = {99, 130, 83, 99};

static void copy(uint8_t *out, const uint8_t *in, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) {
        out[i] = in[i];
    }
}

static bool equal(const uint8_t *a, const uint8_t *b, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static void clear(uint8_t *out, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) {
        out[i] = 0;
    }
}

static unsigned read16(const uint8_t *in)
{
    return ((unsigned)in[0] << 8) | in[1];
}

static void write16(uint8_t *out, unsigned value)
{
    out[0] = value >> 8;
    out[1] = value;
}

static unsigned checksum(const uint8_t *in, unsigned size)
{
    unsigned sum = 0;
    for (unsigned i = 0; i + 1 < size; i += 2) {
        sum += read16(in + i);
    }
    if (size & 1u) {
        sum += (unsigned)in[size - 1] << 8;
    }
    while (sum >> 16) {
        sum = (sum & 0xffffu) + (sum >> 16);
    }
    return sum ^ 0xffffu;
}

static void ipv4(uint8_t *out, const uint8_t dest[4], unsigned protocol, unsigned size)
{
    clear(out, IP_HEADER);
    out[0] = 0x45;
    write16(out + 2, size);
    out[8] = 64;
    out[9] = protocol;
    copy(out + 12, ap_ip, 4);
    copy(out + 16, dest, 4);
    write16(out + 10, checksum(out, IP_HEADER));
}

static unsigned arp(const uint8_t *packet, unsigned size, const uint8_t ap[6],
                    const uint8_t station[6], uint8_t *reply)
{
    static const uint8_t request[] = {0, 1, 8, 0, 6, 4, 0, 1};
    if (size < 28 || !equal(packet, request, sizeof(request)) ||
        !equal(packet + 8, station, 6) || !equal(packet + 24, ap_ip, 4)) {
        return 0;
    }
    copy(reply, request, sizeof(request));
    reply[7] = 2;
    copy(reply + 8, ap, 6);
    copy(reply + 14, ap_ip, 4);
    copy(reply + 18, station, 6);
    copy(reply + 24, packet + 14, 4);
    uart0_puts("WIFI_AP_ARP_REPLY\r\n");
    return 28;
}

static unsigned dhcp(const uint8_t *bootp, unsigned size, const uint8_t station[6], uint8_t *reply)
{
    if (size < BOOTP_OPTIONS + 1 || bootp[0] != 1 || bootp[1] != 1 || bootp[2] != 6 ||
        !equal(bootp + 28, station, 6) || !equal(bootp + 236, cookie, sizeof(cookie))) {
        return 0;
    }
    unsigned kind = 0;
    bool end = false;
    bool other_address = false;
    for (unsigned offset = BOOTP_OPTIONS; offset < size;) {
        unsigned type = bootp[offset++];
        if (type == 255) {
            end = true;
            break;
        }
        if (!type) {
            continue;
        }
        if (offset >= size) {
            return 0;
        }
        unsigned length = bootp[offset++];
        if (length > size - offset) {
            return 0;
        }
        if (type == 53 && length == 1) {
            kind = bootp[offset];
        } else if (type == 54 && length == 4 && !equal(bootp + offset, ap_ip, 4)) {
            return 0;
        } else if (type == 50 && length == 4 && !equal(bootp + offset, station_ip, 4)) {
            other_address = true;
        }
        offset += length;
    }
    if (!end || (kind != 1 && kind != 3) || (kind == 3 && other_address)) {
        return 0;
    }
    enum { BYTES = IP_HEADER + UDP_HEADER + BOOTP_BYTES };
    clear(reply, BYTES);
    ipv4(reply, broadcast, 17, BYTES);
    uint8_t *udp = reply + IP_HEADER;
    write16(udp, 67);
    write16(udp + 2, 68);
    write16(udp + 4, UDP_HEADER + BOOTP_BYTES);
    uint8_t *out = udp + UDP_HEADER;
    out[0] = 2;
    out[1] = 1;
    out[2] = 6;
    copy(out + 4, bootp + 4, 4);
    copy(out + 10, bootp + 10, 2);
    copy(out + 16, station_ip, 4);
    copy(out + 20, ap_ip, 4);
    copy(out + 28, station, 6);
    copy(out + 236, cookie, sizeof(cookie));
    uint8_t *option = out + BOOTP_OPTIONS;
    static const uint8_t options[] = {
        53, 1, 2, 54, 4, 192, 168, 4, 1, 1, 4, 255, 255, 255, 0,
        3, 4, 192, 168, 4, 1, 51, 4, 0, 0, 2, 88, 255,
    };
    copy(option, options, sizeof(options));
    if (kind == 3) {
        option[2] = 5;
        uart0_puts("WIFI_AP_DHCP_ACK 192.168.4.2\r\n");
    }
    return BYTES;
}

unsigned wifi_ap_ipv4_reply(unsigned type, const uint8_t *packet, unsigned size,
                            const uint8_t ap[6], const uint8_t station[6],
                            uint8_t reply[WIFI_AP_IPV4_PACKET])
{
    if (type == 0x0806) {
        return arp(packet, size, ap, station, reply);
    }
    if (type != 0x0800 || size < IP_HEADER || packet[0] >> 4 != 4) {
        return 0;
    }
    unsigned header = (packet[0] & 15u) * 4;
    unsigned total = read16(packet + 2);
    if (header < IP_HEADER || header > total || total > size ||
        (read16(packet + 6) & 0x3fffu) || checksum(packet, header)) {
        return 0;
    }
    const uint8_t *body = packet + header;
    unsigned length = total - header;
    if (packet[9] == 17 && length >= UDP_HEADER && read16(body) == 68 && read16(body + 2) == 67) {
        unsigned udp_length = read16(body + 4);
        if (udp_length >= UDP_HEADER && udp_length <= length) {
            return dhcp(body + UDP_HEADER, udp_length - UDP_HEADER, station, reply);
        }
    } else if (packet[9] == 1 && length >= 8 && length <= WIFI_AP_IPV4_PACKET - IP_HEADER &&
               body[0] == 8 && body[1] == 0 && checksum(body, length) == 0 &&
               equal(packet + 12, station_ip, 4) && equal(packet + 16, ap_ip, 4)) {
        ipv4(reply, station_ip, 1, IP_HEADER + length);
        uint8_t *icmp = reply + IP_HEADER;
        copy(icmp, body, length);
        icmp[0] = 0;
        icmp[2] = 0;
        icmp[3] = 0;
        write16(icmp + 2, checksum(icmp, length));
#if defined(WIFI_RATE_TEST)
        if (length != 308u)
#endif
        {
            uart0_puts("WIFI_AP_ICMP_REPLY\r\n");
        }
        return IP_HEADER + length;
    }
    return 0;
}
