#include "wifi_sha1.h"

struct sha1 {
    uint32_t state[5];
    uint32_t bytes;
    unsigned used;
    uint8_t block[64];
};

static uint32_t rotate(uint32_t value, unsigned bits)
{
    return (value << bits) | (value >> (32u - bits));
}

static void compress(struct sha1 *context)
{
    uint32_t words[16];
    for (unsigned i = 0; i < 16; ++i) {
        const uint8_t *bytes = &context->block[i * 4u];
        words[i] = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
                   ((uint32_t)bytes[2] << 8) | bytes[3];
    }
    uint32_t a = context->state[0];
    uint32_t b = context->state[1];
    uint32_t c = context->state[2];
    uint32_t d = context->state[3];
    uint32_t e = context->state[4];
    for (unsigned i = 0; i < 80; ++i) {
        unsigned slot = i & 15u;
        if (i >= 16) {
            words[slot] = rotate(words[(i - 3) & 15u] ^ words[(i - 8) & 15u] ^
                                 words[(i - 14) & 15u] ^ words[slot], 1);
        }
        uint32_t mask;
        uint32_t constant;
        if (i < 20) {
            mask = (b & c) | (~b & d);
            constant = 0x5a827999u;
        } else if (i < 40) {
            mask = b ^ c ^ d;
            constant = 0x6ed9eba1u;
        } else if (i < 60) {
            mask = (b & c) | (b & d) | (c & d);
            constant = 0x8f1bbcdcu;
        } else {
            mask = b ^ c ^ d;
            constant = 0xca62c1d6u;
        }
        uint32_t next = rotate(a, 5) + mask + e + constant + words[slot];
        e = d;
        d = c;
        c = rotate(b, 30);
        b = a;
        a = next;
    }
    context->state[0] += a;
    context->state[1] += b;
    context->state[2] += c;
    context->state[3] += d;
    context->state[4] += e;
}

static void init(struct sha1 *context)
{
    context->state[0] = 0x67452301u;
    context->state[1] = 0xefcdab89u;
    context->state[2] = 0x98badcfeu;
    context->state[3] = 0x10325476u;
    context->state[4] = 0xc3d2e1f0u;
    context->bytes = 0;
    context->used = 0;
}

static void update(struct sha1 *context, const uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        context->block[context->used++] = data[i];
        ++context->bytes;
        if (context->used == 64) {
            compress(context);
            context->used = 0;
        }
    }
}

static void finish(struct sha1 *context, uint8_t digest[20])
{
    uint32_t size_high = context->bytes >> 29;
    uint32_t size_low = context->bytes << 3;
    unsigned used = context->used;
    context->block[used++] = 0x80;
    if (used > 56) {
        while (used < 64) {
            context->block[used++] = 0;
        }
        compress(context);
        used = 0;
    }
    while (used < 56) {
        context->block[used++] = 0;
    }
    volatile uint8_t *trailer = context->block;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned shift = 24 - i * 8;
        trailer[56 + i] = (uint8_t)(size_high >> shift);
        trailer[60 + i] = (uint8_t)(size_low >> shift);
    }
    compress(context);
    volatile uint8_t *output = digest;
    for (unsigned i = 0; i < 20; ++i) {
        output[i] = (uint8_t)(context->state[i / 4] >> (24 - (i & 3u) * 8));
    }
}

void wifi_hmac_sha1(const uint8_t *key, size_t key_size, const uint8_t *data,
                    size_t size, uint8_t digest[20])
{
    struct sha1 context;
    uint8_t pad[64];
    if (key_size > sizeof(pad)) {
        init(&context);
        update(&context, key, key_size);
        finish(&context, digest);
        key = digest;
        key_size = 20;
    }
    for (unsigned i = 0; i < sizeof(pad); ++i) {
        pad[i] = 0x36 ^ (i < key_size ? key[i] : 0);
    }
    init(&context);
    update(&context, pad, sizeof(pad));
    update(&context, data, size);
    uint8_t inside[20];
    finish(&context, inside);
    for (unsigned i = 0; i < sizeof(pad); ++i) {
        pad[i] ^= 0x36 ^ 0x5c;
    }
    init(&context);
    update(&context, pad, sizeof(pad));
    update(&context, inside, sizeof(inside));
    finish(&context, digest);
}
