/*
 * stubs.h - what a test can set about the board that isn't there
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "board.h"

extern card_state_t stub_card;	/* CARD_OK unless a test says otherwise */
extern uint64_t stub_free_mb;	/* what the card says it has free */
extern size_t stub_dma_free;	/* what on-chip DMA memory says it has free */
void stub_nvs_reset(void);	/* forget every setting */
