#include "wifi_aes.h"

#if defined(__XTENSA__)
#include "mmio.h"
#if defined(WIFI_RATE_TEST)
#include "uart0.h"
#endif

enum {
    AES_KEY = 0x6003a000u, AES_INPUT = 0x6003a020u, AES_OUTPUT = 0x6003a030u,
    AES_MODE = 0x6003a040u, AES_TRIGGER = 0x6003a048u, AES_STATE = 0x6003a04cu,
    AES_DMA_ENABLE = 0x6003a090u,
    CRYPTO_CLK_ENABLE = 0x600c001cu, CRYPTO_RESET = 0x600c0024u,
    AES_CLOCK = 1u << 1, DS_RESET = 1u << 4,
};

static uint32_t crypto_word(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static bool aes_ccmp_block(const uint8_t key[16], uint8_t block[16])
{
    for (unsigned i = 0; i < 16; i += 4) {
        MMIO32(AES_KEY + i) = crypto_word(key + i);
        MMIO32(AES_INPUT + i) = crypto_word(block + i);
    }
    MMIO32(AES_TRIGGER) = 1;
    __asm__ volatile ("memw" ::: "memory");
    for (unsigned poll = 0; poll < 256; ++poll) {
        if (MMIO32(AES_STATE) == 0) {
            for (unsigned i = 0; i < 16; i += 4) {
                uint32_t word = MMIO32(AES_OUTPUT + i);
                for (unsigned j = 0; j < 4; ++j) {
                    block[i + j] = word >> (8u * j);
                }
            }
            return true;
        }
    }
    return false;
}

static bool aes_ccmp_self_test(void)
{
    static const uint8_t expected[] = {
        0x66, 0xe9, 0x4b, 0xd4, 0xef, 0x8a, 0x2c, 0x3b,
        0x88, 0x4c, 0xfa, 0x59, 0xca, 0x34, 0x2b, 0x2e,
    };
    uint8_t block[16] = {0};
    static const uint8_t key[16] = {0};
    MMIO32(CRYPTO_CLK_ENABLE) |= AES_CLOCK;
    MMIO32(CRYPTO_RESET) |= AES_CLOCK;
    MMIO32(CRYPTO_RESET) &= ~(AES_CLOCK | DS_RESET);
    MMIO32(AES_DMA_ENABLE) = 0;
    MMIO32(AES_MODE) = 0;
    if (!aes_ccmp_block(key, block)) {
        return false;
    }
    unsigned difference = 0;
    for (unsigned i = 0; i < sizeof(block); ++i) {
        difference |= block[i] ^ expected[i];
    }
    return difference == 0;
}
#endif

/* AES-128 byte substitutions are generated once from the field definition. */
static uint8_t sbox[256];
static uint8_t inverse_sbox[256];
static bool tables_ready;

static uint8_t double_byte(uint8_t value)
{
    return (uint8_t)((value << 1) ^ (value & 0x80u ? 0x1bu : 0));
}

static uint8_t field_product(uint8_t a, uint8_t b)
{
    uint8_t result = 0;
    while (b) {
        if (b & 1u) {
            result ^= a;
        }
        a = double_byte(a);
        b >>= 1;
    }
    return result;
}

static uint8_t inverse_byte(uint8_t value)
{
    uint8_t result = 1;
    for (unsigned power = 254; power; power >>= 1) {
        if (power & 1u) {
            result = field_product(result, value);
        }
        value = field_product(value, value);
    }
    return result;
}

static void init_tables(void)
{
    for (unsigned i = 0; i < 256; ++i) {
        uint8_t value = inverse_byte(i);
        uint8_t rotated = value;
        uint8_t substitution = value ^ 0x63u;
        for (unsigned bit = 0; bit < 4; ++bit) {
            rotated = (uint8_t)((rotated << 1) | (rotated >> 7));
            substitution ^= rotated;
        }
        sbox[i] = substitution;
        inverse_sbox[substitution] = (uint8_t)i;
    }
    tables_ready = true;
}

void wifi_aes128_init(struct wifi_aes128 *aes, const uint8_t key[16])
{
    if (!tables_ready) {
        init_tables();
    }
    uint8_t *keys = aes->round_keys;
    for (unsigned i = 0; i < 16; ++i) {
        keys[i] = key[i];
    }
    uint8_t constant = 1;
    for (unsigned offset = 16; offset < sizeof(aes->round_keys); offset += 4) {
        uint8_t word[4];
        for (unsigned i = 0; i < 4; ++i) {
            word[i] = keys[offset - 4 + i];
        }
        if ((offset & 15u) == 0) {
            uint8_t first = word[0];
            word[0] = sbox[word[1]] ^ constant;
            word[1] = sbox[word[2]];
            word[2] = sbox[word[3]];
            word[3] = sbox[first];
            constant = double_byte(constant);
        }
        for (unsigned i = 0; i < 4; ++i) {
            keys[offset + i] = keys[offset - 16 + i] ^ word[i];
        }
    }
}

static void add_key(uint8_t block[16], const uint8_t *key)
{
    for (unsigned i = 0; i < 16; ++i) {
        block[i] ^= key[i];
    }
}

static void transform_rows(uint8_t block[16], bool inverse)
{
    uint8_t row[4];
    const uint8_t *table = inverse ? inverse_sbox : sbox;
    for (unsigned r = 0; r < 4; ++r) {
        for (unsigned c = 0; c < 4; ++c) {
            row[c] = table[block[4 * c + r]];
        }
        unsigned shift = inverse ? 4 - r : r;
        for (unsigned c = 0; c < 4; ++c) {
            block[4 * c + r] = row[(c + shift) & 3u];
        }
    }
}

static void mix(uint8_t block[16])
{
    for (unsigned i = 0; i < 16; i += 4) {
        uint8_t *c = block + i;
        uint8_t sum = c[0] ^ c[1] ^ c[2] ^ c[3];
        uint8_t first = c[0];
        for (unsigned j = 0; j < 3; ++j) {
            c[j] ^= sum ^ double_byte(c[j] ^ c[j + 1]);
        }
        c[3] ^= sum ^ double_byte(c[3] ^ first);
    }
}

static void mix_inverse(uint8_t block[16])
{
    for (unsigned i = 0; i < 16; i += 4) {
        uint8_t *c = block + i;
        uint8_t even = double_byte(double_byte(c[0] ^ c[2]));
        uint8_t odd = double_byte(double_byte(c[1] ^ c[3]));
        c[0] ^= even;
        c[2] ^= even;
        c[1] ^= odd;
        c[3] ^= odd;
    }
    mix(block);
}

void wifi_aes128_encrypt(const struct wifi_aes128 *aes, uint8_t block[16])
{
    add_key(block, aes->round_keys);
    for (unsigned round = 1; round < 10; ++round) {
        transform_rows(block, false);
        mix(block);
        add_key(block, aes->round_keys + round * 16);
    }
    transform_rows(block, false);
    add_key(block, aes->round_keys + 160);
}

void wifi_aes128_ccmp_encrypt(const struct wifi_aes128 *aes, uint8_t block[16])
{
#if defined(__XTENSA__)
    /* Both CCMP directions are owned by the radio task. Use hardware for their session keys. */
    static enum { UNCHECKED, AVAILABLE, UNAVAILABLE } engine;
    if (engine == UNCHECKED) {
        engine = aes_ccmp_self_test() ? AVAILABLE : UNAVAILABLE;
#if defined(WIFI_RATE_TEST)
        uart0_puts(engine == AVAILABLE ? "WIFI_AES_HW_ACTIVE\r\n" : "WIFI_AES_SOFTWARE_FALLBACK\r\n");
#endif
    }
    if (engine == AVAILABLE) {
        if (aes_ccmp_block(aes->round_keys, block)) {
            return;
        }
        engine = UNAVAILABLE;
    }
#endif
    wifi_aes128_encrypt(aes, block);
}

static void decrypt(const struct wifi_aes128 *aes, uint8_t block[16])
{
    add_key(block, aes->round_keys + 160);
    for (unsigned round = 9; round; --round) {
        transform_rows(block, true);
        add_key(block, aes->round_keys + 16 * round);
        mix_inverse(block);
    }
    transform_rows(block, true);
    add_key(block, aes->round_keys);
}

bool wifi_aes128_unwrap(const uint8_t key[16], const uint8_t *wrapped,
                       unsigned size, uint8_t *plain)
{
    if (size < 24 || size % 8 || size > 384) {
        return false;
    }
    struct wifi_aes128 aes;
    wifi_aes128_init(&aes, key);
    uint8_t block[16];
    for (unsigned i = 0; i < 8; ++i) {
        block[i] = wrapped[i];
    }
    for (unsigned i = 0; i < size - 8; ++i) {
        plain[i] = wrapped[i + 8];
    }
    unsigned blocks = size / 8 - 1;
    for (unsigned step = 6 * blocks; step; --step) {
        block[6] ^= step >> 8;
        block[7] ^= step;
        unsigned offset = ((step - 1) % blocks) * 8;
        for (unsigned i = 0; i < 8; ++i) {
            block[i + 8] = plain[offset + i];
        }
        decrypt(&aes, block);
        for (unsigned i = 0; i < 8; ++i) {
            plain[offset + i] = block[i + 8];
        }
    }
    unsigned difference = 0;
    for (unsigned i = 0; i < 8; ++i) {
        difference |= block[i] ^ 0xa6u;
    }
    if (difference) {
        volatile uint8_t *erase = plain;
        for (unsigned i = 0; i < size - 8; ++i) {
            erase[i] = 0;
        }
    }
    return difference == 0;
}

bool wifi_aes128_wrap(const uint8_t key[16], const uint8_t *plain,
                     unsigned size, uint8_t *wrapped)
{
    if (size < 16 || size % 8 || size > 376) {
        return false;
    }
    struct wifi_aes128 aes;
    wifi_aes128_init(&aes, key);
    uint8_t block[16];
    for (unsigned i = 0; i < 8; ++i) {
        block[i] = 0xa6;
    }
    for (unsigned i = 0; i < size; ++i) {
        wrapped[i + 8] = plain[i];
    }
    unsigned count = size / 8;
    for (unsigned step = 0; step < 6 * count; ++step) {
        unsigned offset = 8 + (step % count) * 8;
        for (unsigned i = 0; i < 8; ++i) {
            block[i + 8] = wrapped[offset + i];
        }
        wifi_aes128_encrypt(&aes, block);
        block[6] ^= (step + 1) >> 8;
        block[7] ^= step + 1;
        for (unsigned i = 0; i < 8; ++i) {
            wrapped[offset + i] = block[i + 8];
        }
    }
    for (unsigned i = 0; i < 8; ++i) {
        wrapped[i] = block[i];
    }
    return true;
}
