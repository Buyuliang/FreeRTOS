#include "wifi_ccmp.h"

enum { CCMP_HEADER = 8, CCMP_TAG = 8, NON_QOS = 16, MAC_HEADER = 24 };

static unsigned header_size(const uint8_t *frame, unsigned size)
{
    if (size < MAC_HEADER || (frame[0] & 0x4fu) != 0x08 || (frame[1] & 3u) == 3u ||
        (frame[1] & 4u) || (frame[22] & 15u)) {
        return 0;
    }
    if (!(frame[0] & 0x80u)) {
        return MAC_HEADER;
    }
    unsigned bytes = MAC_HEADER + 2u + (frame[1] & 0x80u ? 4u : 0u);
    return size >= bytes && !(frame[24] & 0x80u) ? bytes : 0;
}

static unsigned priority(const uint8_t *frame)
{
    return frame[0] & 0x80u ? frame[24] & 15u : NON_QOS;
}

static void add_auth_block(const struct wifi_aes128 *aes, uint8_t auth[16],
                           const uint8_t *bytes, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) {
        auth[i] ^= bytes[i];
    }
    wifi_aes128_ccmp_encrypt(aes, auth);
}

static void nonce(uint8_t out[13], const uint8_t *frame, const uint8_t pn[6])
{
    unsigned tid = priority(frame);
    out[0] = tid == NON_QOS ? 0 : tid;
    for (unsigned i = 0; i < 6; ++i) {
        out[i + 1] = frame[10 + i];
        out[i + 7] = pn[5 - i];
    }
}

static void auth_start(const struct wifi_aes128 *aes, uint8_t auth[16],
                       const uint8_t *frame, const uint8_t iv[13], unsigned length)
{
    auth[0] = 0x59;
    for (unsigned i = 0; i < 13; ++i) {
        auth[i + 1] = iv[i];
    }
    auth[14] = length >> 8;
    auth[15] = length;
    wifi_aes128_ccmp_encrypt(aes, auth);

    bool qos = priority(frame) != NON_QOS;
    uint8_t aad[26] = {0};
    aad[1] = qos ? 24 : 22;
    aad[2] = frame[0] & 0x8fu;
    aad[3] = frame[1] & (qos ? 0x47u : 0xc7u);
    for (unsigned i = 0; i < 18; ++i) {
        aad[4 + i] = frame[4 + i];
    }
    aad[22] = frame[22] & 15u;
    aad[24] = qos ? frame[24] & 15u : 0;
    add_auth_block(aes, auth, aad, 16);
    add_auth_block(aes, auth, aad + 16, sizeof(aad) - 16);
}

static void stream(const struct wifi_aes128 *aes, const uint8_t iv[13],
                   unsigned counter, uint8_t mask[16])
{
    mask[0] = 1;
    for (unsigned i = 0; i < 13; ++i) {
        mask[i + 1] = iv[i];
    }
    mask[14] = counter >> 8;
    mask[15] = counter;
    wifi_aes128_ccmp_encrypt(aes, mask);
}

void wifi_ccmp_set_key(struct wifi_ccmp_key *key, const uint8_t bytes[16],
                       unsigned index, const uint8_t *receive_pn)
{
    wifi_aes128_init(&key->aes, bytes);
    key->index = index;
    for (unsigned i = 0; i < WIFI_CCMP_PN_BYTES; ++i) {
        key->tx_pn[i] = 0;
        for (unsigned tid = 0; tid < 17; ++tid) {
            key->rx_pn[tid][i] = receive_pn ? receive_pn[i] : 0;
        }
    }
    key->active = true;
#if defined(WIFI_RATE_TEST) && defined(WIFI_STA_LINK)
    key->replay_rejected = 0;
    key->mic_rejected = 0;
#endif
}

static bool next_pn(struct wifi_ccmp_key *key)
{
    for (unsigned i = 0; i < 6; ++i) {
        if (++key->tx_pn[i]) {
            return true;
        }
    }
    key->active = false;
    return false;
}

unsigned wifi_ccmp_encrypt(struct wifi_ccmp_key *key, uint8_t *frame,
                           unsigned header, unsigned size, unsigned capacity)
{
    if (!key->active || size > 65535 || header < MAC_HEADER || header > capacity || size > capacity - header ||
        capacity - header - size < WIFI_CCMP_OVERHEAD ||
        header_size(frame, header) != header || !next_pn(key)) {
        return 0;
    }
    frame[1] |= 0x40u;
    uint8_t iv[13];
    uint8_t tag[16];
    nonce(iv, frame, key->tx_pn);
    auth_start(&key->aes, tag, frame, iv, size);
    for (unsigned i = size; i; --i) {
        frame[header + CCMP_HEADER + i - 1] = frame[header + i - 1];
    }
    uint8_t *ccmp = frame + header;
    ccmp[0] = key->tx_pn[0];
    ccmp[1] = key->tx_pn[1];
    ccmp[2] = 0;
    ccmp[3] = 0x20u | (key->index << 6);
    for (unsigned i = 2; i < 6; ++i) {
        ccmp[i + 2] = key->tx_pn[i];
    }
    uint8_t *payload = ccmp + CCMP_HEADER;
    uint8_t mask[16];
    for (unsigned offset = 0; offset < size; offset += 16) {
        unsigned block = size - offset < 16 ? size - offset : 16;
        add_auth_block(&key->aes, tag, payload + offset, block);
        stream(&key->aes, iv, 1 + offset / 16, mask);
        for (unsigned i = 0; i < block; ++i) {
            payload[offset + i] ^= mask[i];
        }
    }
    stream(&key->aes, iv, 0, mask);
    for (unsigned i = 0; i < CCMP_TAG; ++i) {
        payload[size + i] = tag[i] ^ mask[i];
    }
    return header + size + WIFI_CCMP_OVERHEAD;
}

unsigned wifi_ccmp_key_index(const uint8_t *frame, unsigned size)
{
    unsigned header = header_size(frame, size);
    if (!header || size < header + WIFI_CCMP_OVERHEAD || !(frame[1] & 0x40u) ||
        frame[header + 2] != 0 || (frame[header + 3] & 0x3fu) != 0x20u) {
        return 4;
    }
    return frame[header + 3] >> 6;
}

static bool newer_pn(const uint8_t a[6], const uint8_t b[6])
{
    for (unsigned i = 6; i-- > 0;) {
        if (a[i] != b[i]) {
            return a[i] > b[i];
        }
    }
    return false;
}

unsigned wifi_ccmp_decrypt(struct wifi_ccmp_key *key, const uint8_t *frame,
                           unsigned size, uint8_t *plain, unsigned capacity)
{
    if (!key->active || wifi_ccmp_key_index(frame, size) != key->index) {
        return 0;
    }
    unsigned header = header_size(frame, size);
    unsigned length = size - header - WIFI_CCMP_OVERHEAD;
    if (!length || length > capacity || length > 65535) {
        return 0;
    }
    const uint8_t *ccmp = frame + header;
    uint8_t pn[6] = {ccmp[0], ccmp[1], ccmp[4], ccmp[5], ccmp[6], ccmp[7]};
    uint8_t *last = key->rx_pn[priority(frame)];
    if (!newer_pn(pn, last)) {
#if defined(WIFI_RATE_TEST) && defined(WIFI_STA_LINK)
        ++key->replay_rejected;
#endif
        return 0;
    }
    uint8_t iv[13];
    uint8_t tag[16];
    nonce(iv, frame, pn);
    auth_start(&key->aes, tag, frame, iv, length);
    const uint8_t *ciphertext = ccmp + CCMP_HEADER;
    uint8_t mask[16];
    for (unsigned offset = 0; offset < length; offset += 16) {
        unsigned block = length - offset < 16 ? length - offset : 16;
        stream(&key->aes, iv, 1 + offset / 16, mask);
        for (unsigned i = 0; i < block; ++i) {
            plain[offset + i] = ciphertext[offset + i] ^ mask[i];
        }
        add_auth_block(&key->aes, tag, plain + offset, block);
    }
    stream(&key->aes, iv, 0, mask);
    unsigned difference = 0;
    for (unsigned i = 0; i < CCMP_TAG; ++i) {
        difference |= tag[i] ^ mask[i] ^ ciphertext[length + i];
    }
    if (difference) {
#if defined(WIFI_RATE_TEST) && defined(WIFI_STA_LINK)
        ++key->mic_rejected;
#endif
        return 0;
    }
    for (unsigned i = 0; i < 6; ++i) {
        last[i] = pn[i];
    }
    return length;
}
