#include "wifi_beacon.h"

enum {
    BEACON_HEADER_LENGTH = 36,
    FCS_LENGTH = 4,
    BSSID_OFFSET = 16,
    CAPABILITY_OFFSET = 34,
    IE_SSID = 0,
    IE_DS_PARAMETERS = 3,
    IE_RSN = 48,
    IE_HT_OPERATION = 61,
};

static uint16_t le16(const uint8_t *p)
{
    return p[0] | ((uint16_t)p[1] << 8);
}

static uint8_t rsn_akm(const uint8_t *rsn, size_t length)
{
    enum { PAIRWISE_COUNT = 6, SELECTOR_LENGTH = 4 };
    if (length < PAIRWISE_COUNT + 2 || le16(rsn) != 1) {
        return 0;
    }
    size_t offset = PAIRWISE_COUNT + 2 + (size_t)le16(rsn + PAIRWISE_COUNT) * SELECTOR_LENGTH;
    if (offset + 2 > length) {
        return 0;
    }
    unsigned count = le16(rsn + offset);
    offset += 2;
    if (count > (length - offset) / SELECTOR_LENGTH) {
        return 0;
    }
    uint8_t akm = 0;
    while (count--) {
        const uint8_t *suite = rsn + offset;
        offset += SELECTOR_LENGTH;
        if (suite[0] != 0 || suite[1] != 0x0f || suite[2] != 0xac) {
            continue;
        }
        switch (suite[3]) {
        case 1: case 3: case 5: case 11: case 12: case 13:
            akm |= WIFI_BEACON_AKM_EAP;
            break;
        case 2: case 4: case 6:
            akm |= WIFI_BEACON_AKM_PSK;
            break;
        case 8: case 9:
            akm |= WIFI_BEACON_AKM_SAE;
            break;
        }
    }
    return akm;
}

static bool valid_fcs(const uint8_t *frame, size_t payload_length)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < payload_length; ++i) {
        crc ^= frame[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            uint32_t feedback = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (feedback & UINT32_C(0xedb88320));
        }
    }

    const uint8_t *fcs = frame + payload_length;
    uint32_t received = (uint32_t)fcs[0] | ((uint32_t)fcs[1] << 8) |
                        ((uint32_t)fcs[2] << 16) | ((uint32_t)fcs[3] << 24);
    return ~crc == received;
}

bool wifi_beacon_decode(const uint8_t *frame, size_t length, struct wifi_beacon *beacon)
{
    return length >= BEACON_HEADER_LENGTH + FCS_LENGTH &&
           valid_fcs(frame, length - FCS_LENGTH) &&
           wifi_beacon_decode_mpdu(frame, length - FCS_LENGTH, beacon);
}

bool wifi_beacon_decode_mpdu(const uint8_t *frame, size_t length, struct wifi_beacon *beacon)
{
    if (length < BEACON_HEADER_LENGTH || frame[0] != 0x80 ||
        (frame[1] & 0x03u) || (frame[BSSID_OFFSET] & 1u)) {
        return false;
    }

    const uint8_t *ssid = NULL;
    uint8_t ssid_length = 0;
    uint8_t ds_channel = 0;
    uint8_t ht_channel = 0;
    uint8_t akm = 0;
    bool rsn = false;
    for (size_t i = BEACON_HEADER_LENGTH; i < length;) {
        if (length - i < 2) {
            return false;
        }
        uint8_t id = frame[i++];
        uint8_t count = frame[i++];
        if (count > length - i) {
            return false;
        }
        switch (id) {
        case IE_SSID:
            if (ssid || count > WIFI_SSID_MAX) {
                return false;
            }
            ssid = frame + i;
            ssid_length = count;
            break;
        case IE_DS_PARAMETERS:
            if (count == 1 && frame[i] >= 1 && frame[i] <= 14) {
                ds_channel = frame[i];
            }
            break;
        case IE_RSN:
            rsn = true;
            akm |= rsn_akm(frame + i, count);
            break;
        case IE_HT_OPERATION:
            if (count == 22 && frame[i] >= 1 && frame[i] <= 14) {
                ht_channel = frame[i];
            }
            break;
        }
        i += count;
    }
    if (!ssid) {
        return false;
    }

    for (size_t i = 0; i < sizeof(beacon->bssid); ++i) {
        beacon->bssid[i] = frame[BSSID_OFFSET + i];
    }
    for (size_t i = 0; i < ssid_length; ++i) {
        beacon->ssid[i] = ssid[i];
    }
    beacon->ssid_length = ssid_length;
    beacon->channel = ds_channel ? ds_channel : ht_channel;
    beacon->rssi = 0;
    beacon->akm = akm;
    beacon->rsn = rsn;
    beacon->privacy = (frame[CAPABILITY_OFFSET] & (1u << 4)) != 0;
    return true;
}
