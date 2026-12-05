#include "board.h"
#include "mmio.h"

#define RTC_WDT_CONFIG     0x60008098u
#define RTC_WDT_PROTECT    0x600080B0u
#define RTC_WDT_KEY        0x50D83AA1u
#define RTC_SWD_CONFIG     0x600080B4u
#define RTC_SWD_PROTECT    0x600080B8u
#define RTC_SWD_KEY        0x8F1D312Au
#define RTC_SWD_AUTOFEED   (1u << 31)
#define TG0_WDT_CONFIG     0x6001F048u
#define TG0_WDT_PROTECT    0x6001F064u
#define TG0_WDT_KEY        0x50D83AA1u

#define CPU_PER_CONF       0x600C0010u
#define SYSCLK_CONF        0x600C0060u
#define CPU_PERIOD_MASK    0x3u
#define CLOCK_SOURCE_SHIFT 10u
#define CLOCK_SOURCE_MASK  0x3u
#define CLOCK_DIV_MASK     0x3FFu
#define BOARD_XTAL_HZ      40000000u

#define SYSTIMER_CONF       0x60023000u
#define SYSTIMER_UNIT0_OP   0x60023004u
#define SYSTIMER_UNIT0_HI   0x60023040u
#define SYSTIMER_UNIT0_LO   0x60023044u
#define SYSTIMER_CLK_EN     (1u << 31)
#define SYSTIMER_UNIT0_EN   (1u << 30)
#define SYSTIMER_UPDATE     (1u << 30)
#define SYSTIMER_VALID      (1u << 29)

void board_init(void)
{
    MMIO32(TG0_WDT_PROTECT) = TG0_WDT_KEY;
    MMIO32(TG0_WDT_CONFIG) = 0;
    MMIO32(TG0_WDT_PROTECT) = 0;

    MMIO32(RTC_WDT_PROTECT) = RTC_WDT_KEY;
    MMIO32(RTC_WDT_CONFIG) = 0;
    MMIO32(RTC_WDT_PROTECT) = 0;

    MMIO32(RTC_SWD_PROTECT) = RTC_SWD_KEY;
    MMIO32(RTC_SWD_CONFIG) |= RTC_SWD_AUTOFEED;
    MMIO32(RTC_SWD_PROTECT) = 0;

#if defined(WIFI_AP_LINK)
    MMIO32(SYSTIMER_CONF) |= SYSTIMER_CLK_EN | SYSTIMER_UNIT0_EN;
#endif
}

uint64_t board_time_us(void)
{
    MMIO32(SYSTIMER_UNIT0_OP) = SYSTIMER_UPDATE;
    while (!(MMIO32(SYSTIMER_UNIT0_OP) & SYSTIMER_VALID)) {
    }
    uint64_t ticks = (uint64_t)MMIO32(SYSTIMER_UNIT0_HI) << 32;
    ticks |= MMIO32(SYSTIMER_UNIT0_LO);
    /* The 40 MHz crystal drives the 16 MHz system timer. */
    return ticks >> 4;
}

uint32_t board_cpu_hz(void)
{
    uint32_t config = MMIO32(SYSCLK_CONF);
    uint32_t source = (config >> CLOCK_SOURCE_SHIFT) & CLOCK_SOURCE_MASK;

    switch (source) {
    case 0: /* Crystal with the programmed divider. */
        return BOARD_XTAL_HZ / ((config & CLOCK_DIV_MASK) + 1u);
    case 1: { /* PLL with an 80, 160 or 240 MHz CPU setting. */
        uint32_t period = MMIO32(CPU_PER_CONF) & CPU_PERIOD_MASK;
        return period < 3u ? (period + 1u) * 80000000u : 0u;
    }
    case 2:
        return 20000000u; /* Nominal internal RC clock. */
    default:
        return 0;
    }
}

void board_use_pll(void)
{
    /* The Wi-Fi test starts the 480 MHz BBPLL before selecting it for the CPU. */
    MMIO32(CPU_PER_CONF) = (MMIO32(CPU_PER_CONF) & ~CPU_PERIOD_MASK) | (1u << 2);
    MMIO32(SYSCLK_CONF) =
        (MMIO32(SYSCLK_CONF) & ~((CLOCK_SOURCE_MASK << CLOCK_SOURCE_SHIFT) | CLOCK_DIV_MASK)) |
        (1u << CLOCK_SOURCE_SHIFT);
}
