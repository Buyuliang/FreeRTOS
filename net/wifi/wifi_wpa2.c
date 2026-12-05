#include "wifi_wpa2.h"
#include "wifi_aes.h"
#include "wifi_sha1.h"

enum {
    EAPOL_KEY = 3, EAPOL_RSN = 2, EAPOL_HEADER = 99, EAPOL_MAX = 384,
    KEY_INFO = 5, KEY_REPLAY = 9, KEY_NONCE = 17, KEY_RSC = 65, KEY_MIC = 81, KEY_DATA_SIZE = 97,
    PAIRWISE = 0x8, INSTALL = 0x40, ACK = 0x80, MIC = 0x100, SECURE = 0x200,
    ENCRYPTED_KEY_DATA = 0x1000, DESCRIPTOR = 2,
};

const uint8_t wifi_wpa2_rsn_ie[WIFI_WPA2_RSN_BYTES] = {
    48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 2, 0, 0,
};

static struct {
    uint8_t pmk[32];
    uint8_t local_nonce[32];
    uint8_t remote_nonce[32];
    uint8_t station[6];
    uint8_t bssid[6];
    uint8_t replay[8];
    uint8_t ptk[48];
    uint8_t gtk[16];
    uint8_t group_receive_pn[6];
    unsigned gtk_index;
    unsigned gtk_revision;
    uint8_t reply[WIFI_WPA2_REPLY_BYTES];
    unsigned pending;
    unsigned last_reply;
    unsigned size;
    unsigned last_rx;
    bool active;
    bool installed;
} exchange;

static void copy(uint8_t *to, const uint8_t *from, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        to[i] = from[i];
    }
}

static int compare(const uint8_t *first, const uint8_t *second, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        if (first[i] != second[i]) {
            return first[i] < second[i] ? -1 : 1;
        }
    }
    return 0;
}

static bool mic_matches(const uint8_t *first, const uint8_t *second)
{
    unsigned different = 0;
    for (unsigned i = 0; i < 16; ++i) {
        different |= first[i] ^ second[i];
    }
    return different == 0;
}

static void set16(uint8_t *bytes, unsigned value)
{
    bytes[0] = value >> 8;
    bytes[1] = value;
}

static unsigned be16(const uint8_t *bytes)
{
    return ((unsigned)bytes[0] << 8) | bytes[1];
}

static void ordered_pair(uint8_t *out, const uint8_t *a, const uint8_t *b, unsigned size)
{
    bool swap = compare(a, b, size) > 0;
    copy(out, swap ? b : a, size);
    copy(out + size, swap ? a : b, size);
}

void wifi_wpa2_derive_ptk(const uint8_t pmk[32], const uint8_t station[6],
                          const uint8_t bssid[6], const uint8_t snonce[32],
                          const uint8_t anonce[32], uint8_t ptk[48])
{
    static const uint8_t label[] = "Pairwise key expansion";
    uint8_t input[sizeof(label) + 12 + 64 + 1];
    copy(input, label, sizeof(label));
    ordered_pair(input + sizeof(label), station, bssid, 6);
    ordered_pair(input + sizeof(label) + 12, snonce, anonce, 32);
    for (unsigned chunk = 0; chunk < 3; ++chunk) {
        uint8_t digest[20];
        input[sizeof(input) - 1] = (uint8_t)chunk;
        wifi_hmac_sha1(pmk, 32, input, sizeof(input), digest);
        copy(ptk + 20 * chunk, digest, chunk == 2 ? 8 : sizeof(digest));
    }
}

void wifi_wpa2_begin(const uint8_t pmk[32], const uint8_t nonce[32],
                     const uint8_t station[6], const uint8_t bssid[6])
{
    copy(exchange.pmk, pmk, 32);
    copy(exchange.local_nonce, nonce, 32);
    copy(exchange.station, station, 6);
    copy(exchange.bssid, bssid, 6);
    exchange.pending = 0;
    exchange.last_reply = 0;
    exchange.last_rx = 0;
    exchange.active = true;
    exchange.installed = false;
    exchange.gtk_revision = 0;
}

static void prepare_reply(const uint8_t *request, unsigned message)
{
    unsigned key_data = message == 2 ? WIFI_WPA2_RSN_BYTES : 0;
    unsigned size = EAPOL_HEADER + key_data;
    for (unsigned i = 0; i < size; ++i) {
        exchange.reply[i] = 0;
    }
    exchange.reply[0] = request[0];
    exchange.reply[1] = EAPOL_KEY;
    set16(exchange.reply + 2, size - 4);
    exchange.reply[4] = EAPOL_RSN;
    unsigned info = DESCRIPTOR | MIC;
    if (message != 6) {
        info |= PAIRWISE;
    }
    if (message != 2) {
        info |= SECURE;
    }
    set16(exchange.reply + KEY_INFO, info);
    copy(exchange.reply + KEY_REPLAY, request + KEY_REPLAY, sizeof(exchange.replay));
    set16(exchange.reply + KEY_DATA_SIZE, key_data);
    if (key_data) {
        copy(exchange.reply + KEY_NONCE, exchange.local_nonce, sizeof(exchange.local_nonce));
        copy(exchange.reply + EAPOL_HEADER, wifi_wpa2_rsn_ie, key_data);
    }
    uint8_t digest[20];
    wifi_hmac_sha1(exchange.ptk, 16, exchange.reply, size, digest);
    copy(exchange.reply + KEY_MIC, digest, 16);
    exchange.size = size;
    exchange.pending = message;
    exchange.last_reply = message;
}

static bool verify_mic(const uint8_t *payload, unsigned size)
{
    uint8_t authenticated[EAPOL_MAX];
    copy(authenticated, payload, size);
    for (unsigned i = 0; i < 16; ++i) {
        authenticated[KEY_MIC + i] = 0;
    }
    uint8_t digest[20];
    wifi_hmac_sha1(exchange.ptk, 16, authenticated, size, digest);
    return mic_matches(digest, payload + KEY_MIC);
}

static bool receive_key_data(const uint8_t *payload, unsigned size, bool group_required)
{
    if (!size) {
        return !group_required;
    }
    uint8_t data[EAPOL_MAX];
    if (!wifi_aes128_unwrap(exchange.ptk + 16, payload + EAPOL_HEADER, size, data)) {
        return false;
    }
    unsigned remaining = size - 8;
    for (unsigned offset = 0; offset + 2 <= remaining;) {
        const uint8_t *element = data + offset;
        unsigned length = element[1];
        if (element[0] == 0xdd && length == 0) {
            break;
        }
        if (length > remaining - offset - 2) {
            return false;
        }
        if (element[0] == 0xdd && length == 22 &&
            element[2] == 0 && element[3] == 15 && element[4] == 172 && element[5] == 1) {
            unsigned index = element[6] & 3u;
            if (!exchange.gtk_revision || exchange.gtk_index != index ||
                compare(exchange.gtk, element + 8, 16) != 0) {
                copy(exchange.gtk, element + 8, 16);
                copy(exchange.group_receive_pn, payload + KEY_RSC, 6);
                exchange.gtk_index = index;
                ++exchange.gtk_revision;
            }
            return true;
        }
        offset += length + 2;
    }
    return !group_required;
}

unsigned wifi_wpa2_rx(const uint8_t *payload, unsigned size)
{
    if (!exchange.active || size < EAPOL_HEADER || payload[1] != EAPOL_KEY ||
        payload[4] != EAPOL_RSN) {
        return 0;
    }
    unsigned actual = 4u + be16(payload + 2);
    unsigned info = be16(payload + KEY_INFO);
    if (actual < EAPOL_HEADER || actual > size || actual > EAPOL_MAX ||
        be16(payload + KEY_DATA_SIZE) != actual - EAPOL_HEADER ||
        (info & (ACK | 7)) != (ACK | DESCRIPTOR)) {
        return 0;
    }
    unsigned key_data = actual - EAPOL_HEADER;
    if (!(info & PAIRWISE)) {
        unsigned required = MIC | SECURE | ENCRYPTED_KEY_DATA;
        if (!exchange.installed || (info & required) != required ||
            compare(payload + KEY_REPLAY, exchange.replay, 8) < 0 ||
            !verify_mic(payload, actual) || !receive_key_data(payload, key_data, true)) {
            return 0;
        }
        copy(exchange.replay, payload + KEY_REPLAY, sizeof(exchange.replay));
        prepare_reply(payload, 6);
        return 5;
    }
    if (!(info & MIC)) {
        if (exchange.last_rx >= 3 ||
            (exchange.last_rx && (compare(payload + KEY_REPLAY, exchange.replay, 8) < 0 ||
                                  compare(payload + KEY_NONCE, exchange.remote_nonce, 32) != 0))) {
            return 0;
        }
        copy(exchange.remote_nonce, payload + KEY_NONCE, sizeof(exchange.remote_nonce));
        copy(exchange.replay, payload + KEY_REPLAY, sizeof(exchange.replay));
        wifi_wpa2_derive_ptk(exchange.pmk, exchange.station, exchange.bssid,
                             exchange.local_nonce, exchange.remote_nonce, exchange.ptk);
        prepare_reply(payload, 2);
        exchange.last_rx = 1;
        return 1;
    }
    if (!exchange.last_rx || (info & (INSTALL | SECURE)) != (INSTALL | SECURE) ||
        compare(payload + KEY_REPLAY, exchange.replay, 8) < 0 ||
        compare(payload + KEY_NONCE, exchange.remote_nonce, 32) != 0 || !verify_mic(payload, actual) ||
        (key_data && (!(info & ENCRYPTED_KEY_DATA) || !receive_key_data(payload, key_data, false)))) {
        return 0;
    }
    copy(exchange.replay, payload + KEY_REPLAY, sizeof(exchange.replay));
    prepare_reply(payload, 4);
    exchange.last_rx = 3;
    exchange.installed = true;
    return 3;
}

bool wifi_wpa2_has_reply(void)
{
    return exchange.pending != 0;
}

const uint8_t *wifi_wpa2_reply(unsigned *size, unsigned *message)
{
    if (!exchange.pending) {
        return NULL;
    }
    *size = exchange.size;
    *message = exchange.pending;
    exchange.pending = 0;
    return exchange.reply;
}

bool wifi_wpa2_retry_m4(void)
{
    if (exchange.last_reply != 4 || exchange.pending) {
        return false;
    }
    exchange.pending = 4;
    return true;
}

const uint8_t *wifi_wpa2_pairwise_key(void)
{
    return exchange.installed ? exchange.ptk + 32 : NULL;
}

bool wifi_wpa2_group_key(unsigned *revision, unsigned *index, const uint8_t **key,
                        const uint8_t **receive_pn)
{
    if (!exchange.gtk_revision) {
        return false;
    }
    *revision = exchange.gtk_revision;
    *index = exchange.gtk_index;
    *key = exchange.gtk;
    *receive_pn = exchange.group_receive_pn;
    return true;
}
