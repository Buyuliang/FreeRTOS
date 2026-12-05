#include "esp32s3_wifi_phy.h"

#include "FreeRTOS.h"
#include "board.h"
#include "esp32s3_wifi_phy_profile.h"
#include "mmio.h"
#include "task.h"

#define RTC_OPTIONS          0x60008000u
#define RTC_PLL_POWER_DOWN   ((1u << 10) | (1u << 8) | (1u << 6))
#define RTC_BB_I2C_POWER_UP  (1u << 7)
#define RTC_ANALOG_POWER     0x60008034u
#define RTC_RF_I2C_POWER_UP  ((1u << 31) | (1u << 30) | (1u << 28))
#define EFUSE_RADIO_PACKAGE  0x60007050u
#define EFUSE_PACKAGE_MASK   (7u << 21)
#define WIFI_BB_CONFIG       0x6002600Cu
#define WIFI_BB_ENABLE       (1u << 1)
#define WIFI_BB_MAC_INTERFACE (1u << 28)
#define WIFI_BB_BANDWIDTH    ((1u << 2) | (1u << 3))
#define WIFI_BB_SHARED_CONFIG 0x60026010u
#define WIFI_BB_SHARED_CLOCKS 0x000f000bu
#define WIFI_FE_CLOCKS       0x60006110u
#define WIFI_FE_RX_CLOCKS    ((1u << 14) | (1u << 15))
#define WIFI_FE_PBUS         0x60006104u
#define WIFI_FE_PBUS_FORCE   (1u << 0)
#define WIFI_FE_PBUS_TRIGGER (1u << 1)
#define WIFI_FE_PBUS_BUSY    (1u << 31)
#define WIFI_FE_PBUS_FIELDS  0x0001fffcu
#define WIFI_FE_PBUS_RX_STATE 0x60006118u
#define WIFI_FE_MODE         0x6000610Cu
#define WIFI_FE_PBUS_AUTO    (1u << 27)
#define WIFI_FE_BB_CLOCKS    (1u << 24)
#define WIFI_FE_ADC_CONFIG   0x60006078u
#define WIFI_FE_RX_CONFIG    0x60006040u
#define WIFI_FE_IQ_CORRECTION 0x6000607Cu
#define WIFI_FE_GAIN_COMMAND 0x600060C8u
#define WIFI_FE_GAIN_DATA    0x600060CCu
#define WIFI_FE_GAIN_WRITE_HIGH 0x100f0u
#define WIFI_FE_GAIN_WRITE_LOW 0x1000fu
#define WIFI_NRX_GAIN_SETUP  0x6001C02Cu
#define WIFI_NRX_GAIN_HOLD   (1u << 23)
#define WIFI_NRX_AGC_OVERRIDE 0x6001C030u
#define WIFI_NRX_AGC_CONTROL 0x6001C080u
#define WIFI_NRX_AGC_CONFIG  0x6001C01Cu
#define WIFI_NRX_AGC_ENABLE  0x6001C034u
#define WIFI_NRX_AGC_BLOCK   (1u << 0)
#define WIFI_NRX_AGC_MODE    (0x20u << 16)
#define WIFI_NRX_AGC_MODE_MASK (0xffu << 16)
#define WIFI_NRX_AGC_RUN     (1u << 7)
#define WIFI_NRX_BB_CONFIG   0x6001CC48u
#define WIFI_NRX_NOISE_CTRL  0x6001C018u
#define WIFI_NRX_NOISE_VALUE 0x6001C050u
#define WIFI_NOISE_ENABLE    (1u << 23)
#define WIFI_NOISE_DONE      (1u << 24)
#define WIFI_NOISE_RESTART   (1u << 25)
#define WIFI_IQ_DUMP_CTRL    0x60033D5Cu
#define WIFI_IQ_DUMP_FORMAT  0x60033D90u
#define WIFI_IQ_SRAM_OWNER   0x600C101Cu
#define WIFI_IQ_SRAM         0x3FCD0000u
#define WIFI_IQ_ENABLE       (1u << 31)
#define WIFI_IQ_TRIGGER      (1u << 19)
#define WIFI_IQ_DONE         (1u << 18)
#define WIFI_IQ_16_MSPS      (1u << 16)
#define I2C_MASTER_0         0x6000E000u
#define I2C_ANALOG_CONTROL   0x6000E040u
#define I2C_ANALOG_CONFIG    0x6000E044u
#define I2C_ANALOG_ROUTE     0x6000E048u
#define ANALOG_PLL_POWER_DOWN (1u << 17)
#define ANALOG_PLL_ROUTE_M0  (1u << 14)
#define ANALOG_RF_ROUTE_M0   ((1u << 7) | (1u << 5))
#define ANALOG_RF_POWER_DOWN ((1u << 11) | (1u << 9))
#define ANALOG_RX_ROUTE_M0   (1u << 6)
#define ANALOG_RX_POWER_DOWN (1u << 10)
#define ANALOG_BIAS_ROUTE_M0 (1u << 9)
#define ANALOG_BIAS_POWER_DOWN (1u << 13)
#define ANALOG_COMMON_CLOCK  (1u << 6)
#define PLL_CAL_DONE         (1u << 24)
#define PLL_CAL_STOP         (1u << 2)
#define PLL_CAL_RUN          (1u << 3)
#define I2C_BUSY             (1u << 25)
#define I2C_WRITE            (1u << 24)
#define I2C_START            (1u << 26)

enum {
    BBPLL_SLAVE = 0x66,
    BBPLL_REF_DIV = 2,
    BBPLL_DIVIDER = 3,
    BBPLL_MODE = 4,
    BBPLL_DRIVE = 5,
    BBPLL_CURRENT = 6,
    BBPLL_STATUS = 8,
    BBPLL_BIAS = 9,
    BBPLL_ADC_CURRENT = 10,
    BBPLL_ADC_BIAS_DELAY_MASK = 0x3c,
    BBPLL_ADC_BIAS_DELAY_40MHZ = 0x2c,
    BBPLL_MODE_480MHZ = 0x6b,
    BBPLL_LOCKED = 0x80,
    RFPLL_CAL_SLAVE = 0x62,
    RFPLL_SDM_SLAVE = 0x63,
    RFPLL_CAL_CONTROL = 0,
    RFPLL_CAL_ENABLE = 1u << 5,
    RFPLL_CAL_RESET = 1u << 6,
    RFPLL_CAL_STATUS = 7,
    RFPLL_CAL_DONE = 1u << 1,
    RFPLL_TRIM_CONTROL = 11,
    RFPLL_TRIM_OVERRIDE = 1u << 6,
    RFPLL_SDM_CONTROL = 0,
    RFPLL_SDM_INTEGER = 3,
    RFPLL_SDM_FRACTION_HIGH = 4,
    RFPLL_SDM_FRACTION_LOW = 5,
    RFRX_SLAVE = 0x67,
    RADIO_BIAS_SLAVE = 0x6a,
};

struct analog_setting {
    uint8_t slave;
    uint8_t reg;
    uint8_t value;
};

/* S3 synthesizer power-on settings. The SDM divider is programmed separately. */
static const struct analog_setting rfpll_startup[] = {
    {RFPLL_CAL_SLAVE, 3, 0x7f},
    {RFPLL_CAL_SLAVE, 8, 0x00},
    {RFPLL_CAL_SLAVE, 10, 0xf0},
    {RFPLL_CAL_SLAVE, 9, 0x02},
    {RFPLL_CAL_SLAVE, 4, 0x3f},
    {RFPLL_CAL_SLAVE, RFPLL_CAL_CONTROL, 0xa8},
    {RFPLL_SDM_SLAVE, 1, 0xf3},
    {RFPLL_SDM_SLAVE, 8, 0x94},
};

/* Analog baseband filter settings measured on this board with a live 20 MHz receiver. */
static const struct analog_setting receive_filter[] = {
    {RFRX_SLAVE, 4, 0x23}, {RFRX_SLAVE, 5, 0x23},
    {RFRX_SLAVE, 6, 0x0c}, {RFRX_SLAVE, 7, 0x0c},
    {RFRX_SLAVE, 12, 0x23}, {RFRX_SLAVE, 13, 0x23},
    {RFRX_SLAVE, 14, 0x0c}, {RFRX_SLAVE, 15, 0x0c},
    {RFRX_SLAVE, 20, 0x17}, {RFRX_SLAVE, 21, 0x17},
    {RFRX_SLAVE, 22, 0x12}, {RFRX_SLAVE, 23, 0x12},
    {RFRX_SLAVE, 28, 0x21}, {RFRX_SLAVE, 29, 0x17},
    {RFRX_SLAVE, 30, 0x12}, {RFRX_SLAVE, 31, 0x12},
};

static bool rfpll_configured;

static void wait_us(unsigned us)
{
    uint32_t start;
    uint32_t now;
    uint32_t cycles = (board_cpu_hz() / 1000000u) * us;
    __asm__ volatile ("rsr.ccount %0" : "=a"(start));
    do {
        __asm__ volatile ("rsr.ccount %0" : "=a"(now));
    } while (now - start < cycles);
}

static bool wait_for_bits(uint32_t reg, uint32_t mask, uint32_t expected)
{
    TickType_t start = xTaskGetTickCount();
    do {
        if ((MMIO32(reg) & mask) == expected) {
            return true;
        }
        vTaskDelay(1);
    } while (xTaskGetTickCount() - start < pdMS_TO_TICKS(30));
    return (MMIO32(reg) & mask) == expected;
}

static bool analog_transfer(unsigned slave, unsigned reg, uint32_t write_bits, uint8_t *value)
{
    if (!wait_for_bits(I2C_MASTER_0, I2C_BUSY, 0)) {
        return false;
    }
    MMIO32(I2C_MASTER_0) = I2C_START | write_bits | (reg << 8) | slave;
    wait_us(2);
    if (!wait_for_bits(I2C_MASTER_0, I2C_BUSY, 0)) {
        return false;
    }
    if (value) {
        *value = (uint8_t)(MMIO32(I2C_MASTER_0) >> 16);
    }
    return true;
}

static bool analog_write(unsigned slave, unsigned reg, uint8_t value)
{
    return analog_transfer(slave, reg, I2C_WRITE | ((uint32_t)value << 16), NULL);
}

static bool analog_update(unsigned slave, unsigned reg, uint8_t mask, uint8_t value)
{
    uint8_t current;
    return analog_transfer(slave, reg, 0, &current) &&
           analog_write(slave, reg, (current & ~mask) | value);
}

enum wifi_bbpll_result esp32s3_wifi_bbpll_prepare(struct wifi_bbpll_status *status)
{
    *status = (struct wifi_bbpll_status){0};
#if defined(WIFI_STA_LINK) || defined(WIFI_AP_LINK)
    MMIO32(RTC_ANALOG_POWER) |= 1u << 27;
#endif
    MMIO32(RTC_OPTIONS) &= ~RTC_PLL_POWER_DOWN;
    MMIO32(I2C_ANALOG_ROUTE) |= ANALOG_PLL_ROUTE_M0;
    MMIO32(I2C_ANALOG_CONFIG) &= ~ANALOG_PLL_POWER_DOWN;

    status->analog_control = MMIO32(I2C_ANALOG_CONTROL);
    if (!analog_transfer(BBPLL_SLAVE, BBPLL_MODE, 0, &status->mode) ||
        !analog_transfer(BBPLL_SLAVE, BBPLL_STATUS, 0, &status->pll_status)) {
        return WIFI_BBPLL_BUS_TIMEOUT;
    }
    if ((status->pll_status & BBPLL_LOCKED) && status->mode == BBPLL_MODE_480MHZ) {
        return WIFI_BBPLL_READY;
    }

    /* Clock parameters for the board's 40 MHz crystal and a 480 MHz BBPLL. */
    if (!analog_write(BBPLL_SLAVE, BBPLL_MODE, BBPLL_MODE_480MHZ) ||
        !analog_write(BBPLL_SLAVE, BBPLL_REF_DIV, 5u << 4) ||
        !analog_write(BBPLL_SLAVE, BBPLL_DIVIDER, 8) ||
        !analog_update(BBPLL_SLAVE, BBPLL_DRIVE, 0x77u, 0) ||
        !analog_write(BBPLL_SLAVE, BBPLL_CURRENT, (1u << 6) | (3u << 4) | 3u) ||
        !analog_update(BBPLL_SLAVE, BBPLL_BIAS, 0x03u, 3)) {
        return WIFI_BBPLL_BUS_TIMEOUT;
    }

    MMIO32(I2C_ANALOG_CONTROL) = (MMIO32(I2C_ANALOG_CONTROL) & ~PLL_CAL_STOP) | PLL_CAL_RUN;
    bool calibrated = wait_for_bits(I2C_ANALOG_CONTROL, PLL_CAL_DONE, PLL_CAL_DONE);
    if (calibrated) {
        vTaskDelay(1);
    }
    status->analog_control = MMIO32(I2C_ANALOG_CONTROL);
    MMIO32(I2C_ANALOG_CONTROL) = (status->analog_control & ~PLL_CAL_RUN) | PLL_CAL_STOP;
    if (!analog_transfer(BBPLL_SLAVE, BBPLL_MODE, 0, &status->mode) ||
        !analog_transfer(BBPLL_SLAVE, BBPLL_STATUS, 0, &status->pll_status)) {
        return WIFI_BBPLL_BUS_TIMEOUT;
    }
    if (!calibrated) {
        return WIFI_BBPLL_CAL_TIMEOUT;
    }
    return (status->pll_status & BBPLL_LOCKED) && status->mode == BBPLL_MODE_480MHZ
           ? WIFI_BBPLL_READY : WIFI_BBPLL_UNLOCKED;
}

enum wifi_rfpll_result esp32s3_wifi_rfpll_tune(unsigned channel,
                                              struct wifi_rfpll_status *status)
{
    *status = (struct wifi_rfpll_status){0};
    if (channel < 1 || channel > 13) {
        return WIFI_RFPLL_INVALID_CHANNEL;
    }

    MMIO32(RTC_ANALOG_POWER) |= RTC_RF_I2C_POWER_UP;
    MMIO32(RTC_OPTIONS) |= RTC_BB_I2C_POWER_UP;
    MMIO32(I2C_ANALOG_CONTROL) |= ANALOG_COMMON_CLOCK;
    MMIO32(I2C_ANALOG_ROUTE) |= ANALOG_RF_ROUTE_M0;
    MMIO32(I2C_ANALOG_CONFIG) &= ~ANALOG_RF_POWER_DOWN;
    MMIO32(WIFI_BB_SHARED_CONFIG) |= WIFI_BB_SHARED_CLOCKS;
    MMIO32(WIFI_BB_CONFIG) |= WIFI_BB_ENABLE | WIFI_BB_MAC_INTERFACE;
    MMIO32(WIFI_FE_CLOCKS) |= WIFI_FE_RX_CLOCKS;
    vTaskDelay(1);
    if ((MMIO32(EFUSE_RADIO_PACKAGE) & EFUSE_PACKAGE_MASK) == 0) {
        MMIO32(I2C_ANALOG_ROUTE) |= ANALOG_BIAS_ROUTE_M0;
        MMIO32(I2C_ANALOG_CONFIG) &= ~ANALOG_BIAS_POWER_DOWN;
        if (!analog_write(RADIO_BIAS_SLAVE, 0, 0xfc) ||
            !analog_write(RADIO_BIAS_SLAVE, 1, 0x7c)) {
            return WIFI_RFPLL_BUS_ERROR;
        }
    }
    if (!rfpll_configured) {
        for (unsigned i = 0; i < sizeof(rfpll_startup) / sizeof(rfpll_startup[0]); ++i) {
            const struct analog_setting *setting = &rfpll_startup[i];
            if (!analog_write(setting->slave, setting->reg, setting->value)) {
                return WIFI_RFPLL_BUS_ERROR;
            }
        }
        rfpll_configured = true;
    }

    /* The 40 MHz crystal configuration uses SDM = RF MHz / 30 - 32.
       Store the divider as an integer followed by a 16-bit fraction. */
    uint32_t frequency_mhz = 2407u + 5u * channel;
    uint32_t divider = ((frequency_mhz - 30u * 32u) << 16) / 30u;
    uint8_t integer = (uint8_t)(divider >> 16);
    uint8_t fraction_high = (uint8_t)(divider >> 8);
    uint8_t fraction_low = (uint8_t)divider;

    if (!analog_update(RFPLL_CAL_SLAVE, RFPLL_TRIM_CONTROL, RFPLL_TRIM_OVERRIDE, 0) ||
        !analog_write(RFPLL_SDM_SLAVE, RFPLL_SDM_CONTROL, 0x07) ||
        !analog_write(RFPLL_SDM_SLAVE, RFPLL_SDM_INTEGER, integer) ||
        !analog_write(RFPLL_SDM_SLAVE, RFPLL_SDM_FRACTION_HIGH, fraction_high) ||
        !analog_write(RFPLL_SDM_SLAVE, RFPLL_SDM_FRACTION_LOW, fraction_low) ||
        !analog_write(RFPLL_SDM_SLAVE, RFPLL_SDM_CONTROL, 0x17) ||
        !analog_transfer(RFPLL_SDM_SLAVE, RFPLL_SDM_INTEGER, 0, &status->integer_divider) ||
        !analog_transfer(RFPLL_SDM_SLAVE, RFPLL_SDM_FRACTION_HIGH, 0, &status->fraction_high) ||
        !analog_transfer(RFPLL_SDM_SLAVE, RFPLL_SDM_FRACTION_LOW, 0, &status->fraction_low) ||
        status->integer_divider != integer || status->fraction_high != fraction_high ||
        status->fraction_low != fraction_low) {
        return WIFI_RFPLL_BUS_ERROR;
    }

    if (!analog_update(RFPLL_CAL_SLAVE, RFPLL_CAL_CONTROL, RFPLL_CAL_RESET, RFPLL_CAL_RESET) ||
        !analog_update(RFPLL_CAL_SLAVE, RFPLL_CAL_CONTROL, RFPLL_CAL_ENABLE, 0) ||
        !analog_update(RFPLL_CAL_SLAVE, RFPLL_CAL_CONTROL, RFPLL_CAL_ENABLE, RFPLL_CAL_ENABLE) ||
        !analog_update(RFPLL_CAL_SLAVE, RFPLL_CAL_CONTROL, RFPLL_CAL_RESET, 0)) {
        return WIFI_RFPLL_BUS_ERROR;
    }
    wait_us(20);

    TickType_t start = xTaskGetTickCount();
    do {
        if (!analog_transfer(RFPLL_CAL_SLAVE, RFPLL_CAL_STATUS, 0, &status->calibration) ||
            status->calibration == 0xffu) {
            return WIFI_RFPLL_BUS_ERROR;
        }
        if (status->calibration & RFPLL_CAL_DONE) {
            return WIFI_RFPLL_CAL_DONE;
        }
        vTaskDelay(1);
    } while (xTaskGetTickCount() - start < pdMS_TO_TICKS(30));
    return WIFI_RFPLL_CAL_TIMEOUT;
}

static bool pbus_write(unsigned device, unsigned reg, unsigned value)
{
    uint32_t command = (device << 2) | (value << 6) | (reg << 15);
    MMIO32(WIFI_FE_PBUS) = (MMIO32(WIFI_FE_PBUS) & ~WIFI_FE_PBUS_FIELDS) |
                          (command & WIFI_FE_PBUS_FIELDS) | WIFI_FE_PBUS_TRIGGER;
    bool complete = wait_for_bits(WIFI_FE_CLOCKS, WIFI_FE_PBUS_BUSY, 0);
    MMIO32(WIFI_FE_PBUS) &= ~WIFI_FE_PBUS_TRIGGER;
    return complete;
}

static void seed_rx_gain(void)
{
    /* Seed each gain slot with the same starting RF and baseband gain. */
    for (unsigned slot = 0; slot < 82; ++slot) {
        uint32_t address = slot << 8;
        MMIO32(WIFI_FE_GAIN_DATA) = 0x40200000u;
        MMIO32(WIFI_FE_GAIN_COMMAND) = address + WIFI_FE_GAIN_WRITE_HIGH;
        MMIO32(WIFI_FE_GAIN_DATA) = 0x00010080u;
        MMIO32(WIFI_FE_GAIN_COMMAND) = address + WIFI_FE_GAIN_WRITE_LOW;
    }
    MMIO32(WIFI_NRX_GAIN_SETUP) =
        (MMIO32(WIFI_NRX_GAIN_SETUP) & 0x00ffffffu) | 0x3e000000u | WIFI_NRX_GAIN_HOLD;
    MMIO32(WIFI_NRX_GAIN_SETUP) &= ~WIFI_NRX_GAIN_HOLD;
    MMIO32(WIFI_NRX_AGC_OVERRIDE) &= ~(1u << 8);
}

bool esp32s3_wifi_phy_rx_enable(void)
{
    uint8_t rx_bias;
    MMIO32(I2C_ANALOG_ROUTE) |= ANALOG_RX_ROUTE_M0;
    MMIO32(I2C_ANALOG_CONFIG) &= ~ANALOG_RX_POWER_DOWN;
    if (!analog_update(BBPLL_SLAVE, BBPLL_BIAS, BBPLL_ADC_BIAS_DELAY_MASK,
                       BBPLL_ADC_BIAS_DELAY_40MHZ) ||
        !analog_update(BBPLL_SLAVE, BBPLL_ADC_CURRENT, 3, 1) ||
        !analog_write(RFRX_SLAVE, 2, 0x26) ||
        !analog_transfer(RFRX_SLAVE, 2, 0, &rx_bias) || rx_bias != 0x26) {
        return false;
    }
    for (unsigned i = 0; i < sizeof(receive_filter) / sizeof(receive_filter[0]); ++i) {
        const struct analog_setting *setting = &receive_filter[i];
        if (!analog_write(setting->slave, setting->reg, setting->value)) {
            return false;
        }
    }

    MMIO32(WIFI_FE_MODE) &= ~WIFI_FE_PBUS_AUTO;
    MMIO32(WIFI_FE_PBUS) |= WIFI_FE_PBUS_FORCE;
    MMIO32(WIFI_FE_MODE) |= 1u << 14;
    MMIO32(WIFI_FE_CLOCKS) |= WIFI_FE_BB_CLOCKS;
    MMIO32(WIFI_FE_ADC_CONFIG) |= 1u << 25;
    MMIO32(WIFI_FE_RX_CONFIG) |= 1u << 29;
    MMIO32(WIFI_BB_CONFIG) &= ~WIFI_BB_BANDWIDTH;
    MMIO32(WIFI_NRX_BB_CONFIG) = 0x170433afu;
    if (MMIO32(WIFI_NRX_BB_CONFIG) != 0x170433afu) {
        return false;
    }
    seed_rx_gain();

    /* Clear the two receive bypass paths and bring up the mixer and baseband ADC. */
    if (!pbus_write(4, 1, 0) || !pbus_write(5, 1, 0) ||
        !pbus_write(0, 1, 0x1ee) || !pbus_write(1, 1, 0x189) ||
        !pbus_write(1, 2, 0x160) || !pbus_write(2, 1, 0x104) ||
        !pbus_write(3, 1, 0x10f) || !pbus_write(2, 2, 0x11a) ||
        !pbus_write(3, 2, 0x0fc)) {
        MMIO32(WIFI_FE_PBUS) &= ~WIFI_FE_PBUS_FORCE;
        MMIO32(WIFI_FE_MODE) |= WIFI_FE_PBUS_AUTO;
        return false;
    }

    /* Enable the receiver's I/Q correction path and automatic gain control. */
    MMIO32(WIFI_FE_IQ_CORRECTION) |= 0x18001800u;
    MMIO32(WIFI_NRX_AGC_CONTROL) &= ~WIFI_NRX_AGC_BLOCK;
    MMIO32(WIFI_NRX_AGC_CONFIG) =
        (MMIO32(WIFI_NRX_AGC_CONFIG) & ~WIFI_NRX_AGC_MODE_MASK) | WIFI_NRX_AGC_MODE;
    MMIO32(WIFI_NRX_AGC_ENABLE) |= WIFI_NRX_AGC_RUN;
    return true;
}

void esp32s3_wifi_phy_use_packet_rx(void)
{
    for (unsigned i = 0; i < sizeof(receive_phy_settings) / sizeof(receive_phy_settings[0]); ++i) {
        MMIO32(receive_phy_settings[i].reg) = receive_phy_settings[i].value;
    }
    for (unsigned i = 0; i < sizeof(receive_gain) / sizeof(receive_gain[0]); ++i) {
        if (i == 174 || i == 175) {
            continue;
        }
        uint32_t address = i << 8;
        MMIO32(WIFI_FE_GAIN_DATA) = receive_gain[i][1];
        MMIO32(WIFI_FE_GAIN_COMMAND) = address + WIFI_FE_GAIN_WRITE_HIGH;
        MMIO32(WIFI_FE_GAIN_DATA) = receive_gain[i][0];
        MMIO32(WIFI_FE_GAIN_COMMAND) = address + WIFI_FE_GAIN_WRITE_LOW;
    }
}

bool esp32s3_wifi_phy_measure_noise(uint16_t *raw)
{
    uint32_t saved = MMIO32(WIFI_NRX_NOISE_CTRL);
    uint32_t idle = saved & ~WIFI_NOISE_ENABLE;
    MMIO32(WIFI_NRX_NOISE_CTRL) = idle;
    MMIO32(WIFI_NRX_NOISE_CTRL) = idle | WIFI_NOISE_RESTART;
    MMIO32(WIFI_NRX_NOISE_CTRL) = idle & ~WIFI_NOISE_RESTART;
    MMIO32(WIFI_NRX_NOISE_CTRL) = (idle & ~WIFI_NOISE_RESTART) | WIFI_NOISE_ENABLE;
    bool measured = wait_for_bits(WIFI_NRX_NOISE_CTRL, WIFI_NOISE_DONE, WIFI_NOISE_DONE);
    *raw = MMIO32(WIFI_NRX_NOISE_VALUE) & 0x3ffu;
    MMIO32(WIFI_NRX_NOISE_CTRL) = saved;
    return measured;
}

bool esp32s3_wifi_phy_probe_samples(bool divided_clock, struct wifi_iq_observation *observation)
{
    /* The firmware DRAM ends below the S3 modem's sample dump aperture. */
    enum { SAMPLE_WORDS = 128 };
    static const uint32_t sentinel = 0xa5a0055au;
    volatile uint32_t *samples = (volatile uint32_t *)WIFI_IQ_SRAM;
    uint32_t owner = MMIO32(WIFI_IQ_SRAM_OWNER);
    uint32_t format = MMIO32(WIFI_IQ_DUMP_FORMAT);
    uint32_t control = WIFI_IQ_ENABLE | SAMPLE_WORDS;
    if (divided_clock) {
        control |= WIFI_IQ_16_MSPS;
    }
    *observation = (struct wifi_iq_observation){0};
    observation->pbus_rx = MMIO32(WIFI_FE_PBUS_RX_STATE);
    for (unsigned i = 0; i < SAMPLE_WORDS; ++i) {
        samples[i] = sentinel;
    }
    __asm__ volatile ("memw" ::: "memory");

    MMIO32(WIFI_IQ_DUMP_CTRL) = 0;
    MMIO32(WIFI_IQ_DUMP_FORMAT) = (3u << 18) | (2u << 12) | (1u << 6);
    MMIO32(WIFI_IQ_SRAM_OWNER) = (owner & ~15u) | 4u;
    MMIO32(WIFI_IQ_DUMP_CTRL) = control;
    MMIO32(WIFI_IQ_DUMP_CTRL) = control | WIFI_IQ_TRIGGER;
    MMIO32(WIFI_IQ_DUMP_CTRL) = control;
    bool complete = wait_for_bits(WIFI_IQ_DUMP_CTRL, WIFI_IQ_DONE, WIFI_IQ_DONE);
    MMIO32(WIFI_IQ_DUMP_CTRL) = 0;
    MMIO32(WIFI_IQ_SRAM_OWNER) = owner;
    MMIO32(WIFI_IQ_DUMP_FORMAT) = format;
    __asm__ volatile ("memw" ::: "memory");

    observation->first = samples[0];
    for (unsigned i = 0; i < SAMPLE_WORDS; ++i) {
        uint32_t sample = samples[i];
        if (sample != sentinel) {
            ++observation->written;
            observation->varying += sample != observation->first;
        }
    }
    return complete;
}
