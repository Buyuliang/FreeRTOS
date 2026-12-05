#include "uart0.h"
#include "mmio.h"

#if (defined(WIFI_STA_LINK) || defined(WIFI_AP_LINK)) && !defined(WIFI_CONSOLE_UART0)
#include "board.h"

#define USB_JTAG_FIFO 0x60038000u
#define USB_JTAG_ENDPOINT 0x60038004u
#define USB_JTAG_TX_READY (1u << 1)
#define USB_JTAG_RX_READY (1u << 2)
#define USB_JTAG_FLUSH (1u << 0)

static char pending[64];
static unsigned pending_size;

static void flush_usb(void)
{
    uint32_t start;
    uint32_t now;
#if defined(WIFI_AP_LINK)
    uint32_t timeout = board_cpu_hz() / 500u;
#else
    uint32_t timeout = board_cpu_hz() / 20u;
#endif
    __asm__ volatile ("rsr.ccount %0" : "=a"(start));
    while (!(MMIO32(USB_JTAG_ENDPOINT) & USB_JTAG_TX_READY)) {
        __asm__ volatile ("rsr.ccount %0" : "=a"(now));
        if (now - start >= timeout) {
            pending_size = 0;
            return;
        }
    }
    for (unsigned i = 0; i < pending_size; ++i) {
        MMIO32(USB_JTAG_FIFO) = (uint8_t)pending[i];
    }
    MMIO32(USB_JTAG_ENDPOINT) = USB_JTAG_FLUSH;
    pending_size = 0;
}

void uart0_puts(const char *text)
{
    while (*text) {
        char character = *text++;
        pending[pending_size++] = character;
        if (pending_size == sizeof(pending) || character == '\n') {
            flush_usb();
        }
    }
}

int uart0_getc(void)
{
    if (MMIO32(USB_JTAG_ENDPOINT) & USB_JTAG_RX_READY) {
        return (uint8_t)MMIO32(USB_JTAG_FIFO);
    }
    return -1;
}
#else
#define UART0_FIFO        0x60000000u
#define UART0_STATUS      0x6000001Cu
#define UART_TXFIFO_COUNT (0x3FFu << 16)
#define UART_TXFIFO_FULL  (128u << 16)
#define UART_RXFIFO_COUNT 0x3ffu

void uart0_puts(const char *text)
{
    /* The ESP32-S3 boot ROM configures UART0 for 115200 8N1. */
    for (; *text; ++text) {
        uint32_t timeout = 200000u;
        while ((MMIO32(UART0_STATUS) & UART_TXFIFO_COUNT) >= UART_TXFIFO_FULL) {
            if (--timeout == 0) {
                return;
            }
        }
        MMIO32(UART0_FIFO) = (uint8_t)*text;
    }
}

int uart0_getc(void)
{
    if (MMIO32(UART0_STATUS) & UART_RXFIFO_COUNT) {
        return (uint8_t)MMIO32(UART0_FIFO);
    }
    return -1;
}
#endif
