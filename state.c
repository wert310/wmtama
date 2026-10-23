/*
 * wmtama - A Tamagotchi dockapp based on TamaLIB
 *
 * Copyright (C) 2021 Jean-Christophe Rona <jc@rona.fr> (TamaTool state format)
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * Port of TamaTool's state.c to plain stdio.
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "lib/tamalib.h"

#include "state.h"

#define STATE_FILE_MAGIC				"TLST"
#define STATE_FILE_VERSION				3

/* Magic + version + registers/timers + interrupts + RAM + I/Os */
#define STATE_FILE_SIZE					(4 + 1 + 58 + INT_SLOT_NUM * 3 + MEM_RAM_SIZE + MEM_IO_SIZE)

/* wmtama extension: the display memory is appended, otherwise the parts of the
 * screen that the ROM does not redraw stay blank after loading a state.
 * TamaTool ignores these trailing bytes, and they are optional when loading.
 */
#define STATE_FILE_EXT_SIZE				(STATE_FILE_SIZE + MEM_DISPLAY1_SIZE + MEM_DISPLAY2_SIZE)


static void put_u8(uint8_t **p, uint32_t v)
{
	*(*p)++ = v & 0xFF;
}

static void put_u16(uint8_t **p, uint32_t v)
{
	put_u8(p, v);
	put_u8(p, v >> 8);
}

static void put_u32(uint8_t **p, uint32_t v)
{
	put_u16(p, v);
	put_u16(p, v >> 16);
}

static uint32_t get_u8(const uint8_t **p)
{
	return *(*p)++;
}

static uint32_t get_u16(const uint8_t **p)
{
	uint32_t v = get_u8(p);

	return v | (get_u8(p) << 8);
}

static uint32_t get_u32(const uint8_t **p)
{
	uint32_t v = get_u16(p);

	return v | (get_u16(p) << 16);
}

int state_save(const char *path)
{
	uint8_t buf[STATE_FILE_EXT_SIZE];
	uint8_t *p = buf;
	state_t *state;
	FILE *f;
	uint32_t i;

	state = tamalib_get_state();

	/* First the magic, then the version, and finally the fields of
	 * the state_t struct written as u8, u16 little-endian or u32
	 * little-endian following the struct order
	 */
	memcpy(p, STATE_FILE_MAGIC, 4);
	p += 4;
	put_u8(&p, STATE_FILE_VERSION);

	put_u16(&p, *(state->pc) & 0x1FFF);
	put_u16(&p, *(state->x) & 0xFFF);
	put_u16(&p, *(state->y) & 0xFFF);
	put_u8(&p, *(state->a) & 0xF);
	put_u8(&p, *(state->b) & 0xF);
	put_u8(&p, *(state->np) & 0x1F);
	put_u8(&p, *(state->sp));
	put_u8(&p, *(state->flags) & 0xF);

	put_u32(&p, *(state->tick_counter));
	put_u32(&p, *(state->clk_timer_2hz_timestamp));
	put_u32(&p, *(state->clk_timer_4hz_timestamp));
	put_u32(&p, *(state->clk_timer_8hz_timestamp));
	put_u32(&p, *(state->clk_timer_16hz_timestamp));
	put_u32(&p, *(state->clk_timer_32hz_timestamp));
	put_u32(&p, *(state->clk_timer_64hz_timestamp));
	put_u32(&p, *(state->clk_timer_128hz_timestamp));
	put_u32(&p, *(state->clk_timer_256hz_timestamp));
	put_u32(&p, *(state->prog_timer_timestamp));
	put_u8(&p, *(state->prog_timer_enabled) & 0x1);
	put_u8(&p, *(state->prog_timer_data));
	put_u8(&p, *(state->prog_timer_rld));
	put_u32(&p, *(state->call_depth));

	for (i = 0; i < INT_SLOT_NUM; i++) {
		put_u8(&p, state->interrupts[i].factor_flag_reg & 0xF);
		put_u8(&p, state->interrupts[i].mask_reg & 0xF);
		put_u8(&p, state->interrupts[i].triggered & 0x1);
	}

	/* First 640 half bytes correspond to the RAM */
	for (i = 0; i < MEM_RAM_SIZE; i++) {
		put_u8(&p, GET_RAM_MEMORY(state->memory, i + MEM_RAM_ADDR));
	}

	/* I/Os are from 0xF00 to 0xF7F */
	for (i = 0; i < MEM_IO_SIZE; i++) {
		put_u8(&p, GET_IO_MEMORY(state->memory, i + MEM_IO_ADDR));
	}

	for (i = 0; i < MEM_DISPLAY1_SIZE; i++) {
		put_u8(&p, GET_DISP1_MEMORY(state->memory, i + MEM_DISPLAY1_ADDR));
	}

	for (i = 0; i < MEM_DISPLAY2_SIZE; i++) {
		put_u8(&p, GET_DISP2_MEMORY(state->memory, i + MEM_DISPLAY2_ADDR));
	}

	f = fopen(path, "wb");
	if (f == NULL) {
		fprintf(stderr, "Cannot create state file \"%s\" !\n", path);
		return -1;
	}

	if (fwrite(buf, p - buf, 1, f) != 1 || fclose(f) != 0) {
		fprintf(stderr, "Failed to write to state file \"%s\" !\n", path);
		return -1;
	}

	return 0;
}

int state_load(const char *path)
{
	uint8_t buf[STATE_FILE_EXT_SIZE + 1];
	const uint8_t *p = buf;
	state_t *state;
	FILE *f;
	size_t len;
	uint32_t i;

	f = fopen(path, "rb");
	if (f == NULL) {
		return -1;
	}

	len = fread(buf, 1, sizeof(buf), f);
	fclose(f);

	if (len != STATE_FILE_SIZE && len != STATE_FILE_EXT_SIZE) {
		fprintf(stderr, "Invalid state file size in \"%s\" !\n", path);
		return -1;
	}

	if (memcmp(p, STATE_FILE_MAGIC, 4)) {
		fprintf(stderr, "Wrong state file magic in \"%s\" !\n", path);
		return -1;
	}
	p += 4;

	if (get_u8(&p) != STATE_FILE_VERSION) {
		fprintf(stderr, "Unsupported version %u (expected %u) in state file \"%s\" !\n", buf[4], STATE_FILE_VERSION, path);
		return -1;
	}

	state = tamalib_get_state();

	*(state->pc) = get_u16(&p) & 0x1FFF;
	*(state->x) = get_u16(&p) & 0xFFF;
	*(state->y) = get_u16(&p) & 0xFFF;
	*(state->a) = get_u8(&p) & 0xF;
	*(state->b) = get_u8(&p) & 0xF;
	*(state->np) = get_u8(&p) & 0x1F;
	*(state->sp) = get_u8(&p);
	*(state->flags) = get_u8(&p) & 0xF;

	*(state->tick_counter) = get_u32(&p);
	*(state->clk_timer_2hz_timestamp) = get_u32(&p);
	*(state->clk_timer_4hz_timestamp) = get_u32(&p);
	*(state->clk_timer_8hz_timestamp) = get_u32(&p);
	*(state->clk_timer_16hz_timestamp) = get_u32(&p);
	*(state->clk_timer_32hz_timestamp) = get_u32(&p);
	*(state->clk_timer_64hz_timestamp) = get_u32(&p);
	*(state->clk_timer_128hz_timestamp) = get_u32(&p);
	*(state->clk_timer_256hz_timestamp) = get_u32(&p);
	*(state->prog_timer_timestamp) = get_u32(&p);
	*(state->prog_timer_enabled) = get_u8(&p) & 0x1;
	*(state->prog_timer_data) = get_u8(&p);
	*(state->prog_timer_rld) = get_u8(&p);
	*(state->call_depth) = get_u32(&p);

	for (i = 0; i < INT_SLOT_NUM; i++) {
		state->interrupts[i].factor_flag_reg = get_u8(&p) & 0xF;
		state->interrupts[i].mask_reg = get_u8(&p) & 0xF;
		state->interrupts[i].triggered = get_u8(&p) & 0x1;
	}

	/* First 640 half bytes correspond to the RAM */
	for (i = 0; i < MEM_RAM_SIZE; i++) {
		SET_RAM_MEMORY(state->memory, i + MEM_RAM_ADDR, get_u8(&p) & 0xF);
	}

	/* I/Os are from 0xF00 to 0xF7F */
	for (i = 0; i < MEM_IO_SIZE; i++) {
		SET_IO_MEMORY(state->memory, i + MEM_IO_ADDR, get_u8(&p) & 0xF);
	}

	if (len == STATE_FILE_EXT_SIZE) {
		for (i = 0; i < MEM_DISPLAY1_SIZE; i++) {
			SET_DISP1_MEMORY(state->memory, i + MEM_DISPLAY1_ADDR, get_u8(&p) & 0xF);
		}

		for (i = 0; i < MEM_DISPLAY2_SIZE; i++) {
			SET_DISP2_MEMORY(state->memory, i + MEM_DISPLAY2_ADDR, get_u8(&p) & 0xF);
		}
	}

	tamalib_refresh_hw();

	return 0;
}
