/*
 * video_esp32.h - what the USB control link can read from the video layer
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

bool video_snapshot_info(int *w, int *h, int *bits, uint32 *row_bytes, const uint8 **pixels, const uint16 **palette);
void video_hook_frame_banks(void);
int video_panel_mismatches(void);
