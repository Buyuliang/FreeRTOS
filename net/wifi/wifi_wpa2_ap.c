#include "wifi_wpa2_ap.h"
#include "wifi_wpa2.h"
#include "wifi_aes.h"
#include "wifi_sha1.h"

enum {
    EAPOL_KEY_HEADER = 99, EAPOL_KEY_MAX = 384, KEY_INFO = 5, KEY_REPLAY = 9,
    KEY_NONCE = 17, KEY_MIC = 81, KEY_DATA_LENGTH = 97,
    INFO_M1 = 0x008a, INFO_M2 = 0x010a, INFO_M3 = 0x13ca, INFO_M4 = 0x030a,
};

static void copy(uint8_t *out, const uint8_t *in, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) {
        out[i] = in[i];
    }
}

static void write16(uint8_t *out, unsigned value)
{
    out[0] = value >> 8;
    out[1] = value;
}

static unsigned read16(const uint8_t *in)
{
    return ((unsigned)in[0] << 8) | in[1];
}

static unsigned mismatch(const uint8_t *a, const uint8_t *b, unsigned bytes)
{
    unsigned difference = 0;
    for (unsigned i = 0; i < bytes; ++i) {
        difference |= a[i] ^ b[i];
    }
    return difference;
}

static void replay_bytes(uint8_t out[8], uint32_t replay)
{
    for (unsigned i = 0; i < 4; ++i) {
        out[i] = 0;
        out[i + 4] = (uint8_t)(replay >> (24u - i * 8u));
    }
}

void wifi_wpa2_ap_start(struct wifi_wpa2_ap *peer, const uint8_t pmk[32], const uint8_t gtk[16],
                        const uint8_t nonce[32], const uint8_t station[6], const uint8_t bssid[6],
                        uint32_t replay)
{
    peer->pmk = pmk;
    peer->gtk = gtk;
    copy(peer->anonce, nonce, 32);
    copy(peer->station, station, 6);
    copy(peer->bssid, bssid, 6);
    peer->replay = replay;
    peer->state = WIFI_AP_KEY_M1;
}

unsigned wifi_wpa2_ap_output(const struct wifi_wpa2_ap *peer, uint8_t *frame)
{
    if (peer->state != WIFI_AP_KEY_M1 && peer->state != WIFI_AP_KEY_M3) {
        return 0;
    }
    bool third = peer->state == WIFI_AP_KEY_M3;
    enum { WRAPPED_BYTES = 56 };
    unsigned size = EAPOL_KEY_HEADER + (third ? WRAPPED_BYTES : 0);
    for (unsigned i = 0; i < size; ++i) {
        frame[i] = 0;
    }
    frame[0] = 2;
    frame[1] = 3;
    write16(frame + 2, size - 4);
    frame[4] = 2;
    write16(frame + KEY_INFO, third ? INFO_M3 : INFO_M1);
    write16(frame + 7, 16);
    replay_bytes(frame + KEY_REPLAY, peer->replay);
    copy(frame + KEY_NONCE, peer->anonce, sizeof(peer->anonce));
    if (third) {
        uint8_t plain[48];
        static const uint8_t kde[] = {0xdd, 22, 0, 15, 172, 1, 1, 0};
        copy(plain, wifi_wpa2_rsn_ie, WIFI_WPA2_RSN_BYTES);
        copy(plain + WIFI_WPA2_RSN_BYTES, kde, sizeof(kde));
        copy(plain + WIFI_WPA2_RSN_BYTES + sizeof(kde), peer->gtk, 16);
        plain[46] = 0xdd;
        plain[47] = 0;
        if (!wifi_aes128_wrap(peer->ptk + 16, plain, sizeof(plain), frame + EAPOL_KEY_HEADER)) {
            return 0;
        }
        write16(frame + KEY_DATA_LENGTH, WRAPPED_BYTES);
        uint8_t digest[20];
        wifi_hmac_sha1(peer->ptk, 16, frame, size, digest);
        copy(frame + KEY_MIC, digest, 16);
    }
    return size;
}

void wifi_wpa2_ap_input(struct wifi_wpa2_ap *peer, const uint8_t *frame, unsigned size)
{
    if ((peer->state != WIFI_AP_KEY_M1 && peer->state != WIFI_AP_KEY_M3) ||
        size < EAPOL_KEY_HEADER || frame[1] != 3 || frame[4] != 2) {
        return;
    }
    unsigned actual = 4u + read16(frame + 2);
    if (actual < EAPOL_KEY_HEADER || actual > size || actual > EAPOL_KEY_MAX ||
        read16(frame + KEY_DATA_LENGTH) != actual - EAPOL_KEY_HEADER) {
        return;
    }
    uint8_t replay[8];
    replay_bytes(replay, peer->replay);
    if (mismatch(replay, frame + KEY_REPLAY, sizeof(replay))) {
        return;
    }
    bool second = peer->state == WIFI_AP_KEY_M1;
    if (read16(frame + KEY_INFO) != (second ? INFO_M2 : INFO_M4)) {
        return;
    }
    if (second) {
        wifi_wpa2_derive_ptk(peer->pmk, peer->station, peer->bssid, frame + KEY_NONCE,
                             peer->anonce, peer->ptk);
    }
    uint8_t body[EAPOL_KEY_MAX];
    copy(body, frame, actual);
    for (unsigned i = 0; i < 16; ++i) {
        body[KEY_MIC + i] = 0;
    }
    uint8_t digest[20];
    wifi_hmac_sha1(peer->ptk, 16, body, actual, digest);
    if (mismatch(digest, frame + KEY_MIC, 16)) {
        return;
    }
    if (second) {
        ++peer->replay;
        peer->state = WIFI_AP_KEY_M3;
    } else {
        peer->state = WIFI_AP_KEY_READY;
    }
}
