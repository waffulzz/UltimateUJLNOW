/* H8/300H sub-CPU core (System 12 sound and I/O processor, H8/3002). */
#pragma once
#include <stdint.h>

void h8_reset(void);
void h8_run(uint64_t states);   /* run for about this many clock states */
void h8_irq(int line);          /* pulse external IRQn (edge) */
uint64_t h8_states(void);
extern uint32_t g_h8_pc;

/* off-chip bus, provided by the board (big-endian 16-bit bus; 16-bit accesses are even-aligned) */
uint8_t  h8_bus_read8(uint32_t a);
uint16_t h8_bus_read16(uint32_t a);
void     h8_bus_write8(uint32_t a, uint8_t v);
void     h8_bus_write16(uint32_t a, uint16_t v);
/* on-chip port registers (0xFFFFxx): return 1 if handled */
int h8_bus_port_read(uint32_t a, uint8_t *v);
int h8_bus_port_write(uint32_t a, uint8_t v);
