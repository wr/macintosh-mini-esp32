/*
 * audio_esp32.cpp - Mac sound out of the board's speaker
 *
 * One format: 16-bit stereo. The Mac is told 22254.5 Hz, the rate Macs have
 * used since 1984; the speaker plays it at 22050 Hz. A task on core 0 asks the Mac for each block through the audio
 * interrupt, then hands it to the codec, whose blocking write keeps time.
 *
 * Also plays the startup chime (chime.wav on the card) before the Mac starts.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "audio.h"
#include "audio_defs.h"
#include "board.h"
#include "audio_esp32.h"

#include <math.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "sound";

#define FRAMES_PER_BLOCK 1024
#define MAC_MAX_VOLUME 0x0100

static SemaphoreHandle_t irq_done;
static int16 *block;	/* one block, host-endian stereo */
static int main_volume = MAC_MAX_VOLUME, speaker_volume = MAC_MAX_VOLUME;
static bool main_mute, speaker_mute;
static bool speaker_ok;

static void stream_task(void *arg)
{
	for (;;) {
		bool played = false;
		if (AudioStatus.num_sources) {
			SetInterruptFlag(INTFLAG_AUDIO);
			TriggerInterrupt();
			if (xSemaphoreTake(irq_done, pdMS_TO_TICKS(200)) == pdTRUE) {
				uint32 info = ReadMacInt32(audio_data + adatStreamInfo);
				if (info && !main_mute && !speaker_mute) {
					int frames = ReadMacInt32(info + scd_sampleCount);
					if (frames > FRAMES_PER_BLOCK) frames = FRAMES_PER_BLOCK;
					int channels = ReadMacInt16(info + scd_numChannels);
					int bits = ReadMacInt16(info + scd_sampleSize);
					uint32 src = ReadMacInt32(info + scd_buffer);
					int vol = main_volume * speaker_volume / MAC_MAX_VOLUME;
					for (int i = 0; i < frames; i++) {
						int l, r;
						if (bits == 8) {
							l = ((int)ReadMacInt8(src + i * channels) - 128) << 8;
							r = channels == 2 ? ((int)ReadMacInt8(src + i * 2 + 1) - 128) << 8 : l;
						} else {
							l = (int16)ReadMacInt16(src + i * channels * 2);
							r = channels == 2 ? (int16)ReadMacInt16(src + i * 4 + 2) : l;
						}
						block[2 * i] = (int16)(l * vol / MAC_MAX_VOLUME);
						block[2 * i + 1] = (int16)(r * vol / MAC_MAX_VOLUME);
					}
					if (frames > 0) {
						board_audio_write(block, frames);
						played = true;
					}
				}
			}
		}
		if (!played) vTaskDelay(pdMS_TO_TICKS(10));
	}
}

void AudioInit(void)
{
	AudioStatus.sample_rate = 0x56ee8ba3;	/* 22254.545 Hz, 16.16 fixed point */
	AudioStatus.sample_size = 16;
	AudioStatus.channels = 2;
	AudioStatus.mixer = 0;
	AudioStatus.num_sources = 0;
	audio_component_flags = cmpWantsRegisterMessage | kStereoOut | k16BitOut;
	if (PrefsFindBool("nosound") || !speaker_ok) return;

	audio_sample_rates.push_back(AudioStatus.sample_rate);
	audio_sample_sizes.push_back(16);
	audio_channel_counts.push_back(2);
	audio_frames_per_block = FRAMES_PER_BLOCK;

	block = (int16 *)heap_caps_malloc(FRAMES_PER_BLOCK * 4, MALLOC_CAP_INTERNAL);
	irq_done = xSemaphoreCreateBinary();
	if (!block || !irq_done) return;
	xTaskCreatePinnedToCore(stream_task, "sound", 4096, NULL, 8, NULL, 0);
	audio_open = true;
}

void AudioExit(void) {}
void audio_enter_stream(void) {}
void audio_exit_stream(void) {}

/* Runs on the 68k thread when the stream task raised INTFLAG_AUDIO */
void AudioInterrupt(void)
{
	if (AudioStatus.mixer) {
		M68kRegisters r;
		r.a[0] = audio_data + adatStreamInfo;
		r.a[1] = AudioStatus.mixer;
		Execute68k(audio_data + adatGetSourceData, &r);
	} else {
		WriteMacInt32(audio_data + adatStreamInfo, 0);
	}
	xSemaphoreGive(irq_done);
}

bool audio_set_sample_rate(int index) { return index == 0; }
bool audio_set_sample_size(int index) { return index == 0; }
bool audio_set_channels(int index) { return index == 0; }

bool audio_get_main_mute(void) { return main_mute; }
uint32 audio_get_main_volume(void) { return ((uint32)main_volume << 16) | main_volume; }
bool audio_get_speaker_mute(void) { return speaker_mute; }
uint32 audio_get_speaker_volume(void) { return ((uint32)speaker_volume << 16) | speaker_volume; }
void audio_set_main_mute(bool mute) { main_mute = mute; }
void audio_set_speaker_mute(bool mute) { speaker_mute = mute; }

static int clamp_volume(uint32 vol)
{
	int v = (int)(((vol >> 16) + (vol & 0xffff)) / 2);
	return v > MAC_MAX_VOLUME ? MAC_MAX_VOLUME : v;
}
void audio_set_main_volume(uint32 vol) { main_volume = clamp_volume(vol); }
void audio_set_speaker_volume(uint32 vol) { speaker_volume = clamp_volume(vol); }

/* ------------------------------------------------------------ startup chime */

static uint32 le32(const uint8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32)p[3] << 24; }
static uint16 le16(const uint8 *p) { return (uint16)(p[0] | p[1] << 8); }

/* Play a 16-bit PCM WAV (mono or stereo, about 22 kHz) from the card. False if it couldn't. */
bool audio_play_chime(const char *path)
{
	if (!speaker_ok) return false;
	FILE *f = fopen(path, "rb");
	if (!f) return false;
	bool played = false;
	uint8 hdr[12];
	int channels = 0, bits = 0;
	uint32 rate = 0;
	if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) goto done;
	for (;;) {
		uint8 ch[8];
		if (fread(ch, 1, 8, f) != 8) goto done;
		uint32 size = le32(ch + 4);
		if (!memcmp(ch, "fmt ", 4)) {
			uint8 fmt[16];
			if (size < 16 || fread(fmt, 1, 16, f) != 16) goto done;
			channels = le16(fmt + 2);
			rate = le32(fmt + 4);
			bits = le16(fmt + 14);
			fseek(f, size - 16 + (size & 1), SEEK_CUR);
		} else if (!memcmp(ch, "data", 4)) {
			if (bits != 16 || channels < 1 || channels > 2) {
				ESP_LOGW(TAG, "%s: only 16-bit mono or stereo WAV plays", path);
				goto done;
			}
			static int16 in[512], out[2048];
			int repeat = rate && rate < 16000 ? 2 : 1;	/* 11127 Hz */
			int step_in = rate > 33000 ? 2 : 1;	/* 44100 Hz */
			uint32 left = size;
			while (left) {
				size_t want = left < sizeof(in) ? left : sizeof(in);
				size_t got = fread(in, 1, want, f);
				if (!got) break;
				left -= got;
				int frames = (int)(got / (2 * channels));
				/* The chimes come at 11 kHz, 22 kHz or 44 kHz; the speaker runs
				 * at 22 kHz, so repeat or skip samples to match. */
				int o = 0;
				for (int i = 0; i < frames; i += step_in) {
					int16 l = in[i * channels], r = in[i * channels + channels - 1];
					for (int k = 0; k < repeat && o < 1024; k++, o++) out[2 * o] = l, out[2 * o + 1] = r;
				}
				board_audio_write(out, o);
				played = true;
			}
			goto done;
		} else {
			fseek(f, size + (size & 1), SEEK_CUR);
		}
	}
done:
	fclose(f);
	return played;
}

/* Two notes made here, so nothing of Apple's is needed: each a sine that dies away. About a
 * third of a second, and it returns when they've played. */
void audio_play_result(bool good)
{
	if (!speaker_ok) return;
	static const float notes[2][2] = {{311.1f, 233.1f}, {880.0f, 1318.5f}};	/* Hz: bad, good */
	static int16 out[2 * 256];
	const int len = BOARD_AUDIO_RATE * (good ? 150 : 200) / 1000;	/* frames a note */
	for (int n = 0; n < 2; n++) {
		float phase = 0, step = 2 * (float)M_PI * notes[good][n] / BOARD_AUDIO_RATE;
		for (int at = 0; at < len;) {
			int o = 0;
			for (; o < 256 && at < len; o++, at++, phase += step) {
				float fade = 1.0f - (float)at / len, start = at < 64 ? at / 64.0f : 1.0f;	/* no click */
				int16 v = (int16)(sinf(phase) * fade * fade * start * 9000);
				out[2 * o] = out[2 * o + 1] = v;
			}
			board_audio_write(out, o);
		}
	}
}

void audio_board_init(void)
{
	speaker_ok = board_audio_init();
}
