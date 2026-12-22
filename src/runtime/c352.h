/* Namco C352 PCM sound chip. */
#pragma once
#include <stdint.h>

void c352_init(const uint8_t *wave_rom, uint32_t size); /* size: power of two */
uint16_t c352_read(uint32_t word);
void c352_write(uint32_t word, uint16_t v);
extern int g_c352_center;        /* play every voice equally on both sides, at the level of its louder side */
void c352_render(int32_t *lr);   /* one sample at the chip rate */
