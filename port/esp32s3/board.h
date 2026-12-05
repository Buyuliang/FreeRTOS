#ifndef BOARD_H
#define BOARD_H

#include <stdint.h>

void board_init(void);
uint32_t board_cpu_hz(void);
void board_use_pll(void);
uint64_t board_time_us(void);
void port_update_tick_clock(void);

#endif
