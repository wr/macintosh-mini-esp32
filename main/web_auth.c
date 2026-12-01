/*
 * web_auth.c - the web pages' password
 *
 * Kept in NVS as a salted PBKDF2 hash, never the password itself, beside a
 * random key made each time the password is set. A browser that signs in gets
 * the key as its cookie, so it stays signed in across the Mini's restarts,
 * and setting the password again (a new key) signs every browser out.
 *
 * The pages are plain HTTP: the password and the cookie cross the owner's
 * Wi-Fi as they are. This keeps other people on the network out of the page;
 * it doesn't hide anything from someone who can listen to the network.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "web_auth.h"

#include <stdio.h>
#include <string.h>
#include <sys/lock.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#include "nvs.h"

static const char *TAG = "web-auth";

#define NVS_NS "web"
#define COOKIE "mini"
#define ROUNDS 10000	/* signing in takes half a second on the P4: slow to guess, quick enough */
#define TRIES 5	/* wrong passwords in a row before the wait */
#define WAIT_US (60 * 1000000LL)

static _lock_t lock;
static bool loaded, on;	/* the rest under lock */
static uint8_t salt[16], hash[32], key[32];
static volatile uint32_t changes;
static int wrong;
static int64_t wait_until;

static bool derive(const char *password, const uint8_t *with_salt, uint8_t *out)
{
	return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, (const unsigned char *)password, strlen(password), with_salt,
	                                     sizeof(salt), ROUNDS, sizeof(hash), out) == 0;
}

/* Without stopping at the first difference, so how long it takes says nothing */
static bool same(const uint8_t *a, const uint8_t *b, size_t n)
{
	uint8_t d = 0;
	for (size_t i = 0; i < n; i++) d |= a[i] ^ b[i];
	return d == 0;
}

/* Call with the lock held */
static void load(void)
{
	if (loaded) return;
	loaded = true;
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
	size_t ns = sizeof(salt), nh = sizeof(hash), nk = sizeof(key);
	on = nvs_get_blob(h, "salt", salt, &ns) == ESP_OK && ns == sizeof(salt) && nvs_get_blob(h, "hash", hash, &nh) == ESP_OK &&
	     nh == sizeof(hash) && nvs_get_blob(h, "key", key, &nk) == ESP_OK && nk == sizeof(key);
	nvs_close(h);
}

bool web_auth_on(void)
{
	_lock_acquire(&lock);
	load();
	bool is = on;
	_lock_release(&lock);
	return is;
}

uint32_t web_auth_changes(void) { return changes; }

bool web_auth_set(const char *password)
{
	bool want = password && password[0];
	uint8_t s[sizeof(salt)], d[sizeof(hash)], k[sizeof(key)];
	if (want) {
		if (strlen(password) > WEB_AUTH_MAX) return false;
		esp_fill_random(s, sizeof(s));
		esp_fill_random(k, sizeof(k));
		if (!derive(password, s, d)) return false;
	}
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
	bool ok;
	if (want) {
		ok = nvs_set_blob(h, "salt", s, sizeof(s)) == ESP_OK && nvs_set_blob(h, "hash", d, sizeof(d)) == ESP_OK &&
		     nvs_set_blob(h, "key", k, sizeof(k)) == ESP_OK;
	} else {
		esp_err_t err = nvs_erase_all(h);
		ok = err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND;
	}
	ok = ok && nvs_commit(h) == ESP_OK;
	nvs_close(h);
	if (!ok) {
		ESP_LOGW(TAG, "the password didn't save");
		return false;
	}
	_lock_acquire(&lock);
	loaded = true;
	bool was = on;
	on = want;
	if (want) {
		memcpy(salt, s, sizeof(salt));
		memcpy(hash, d, sizeof(hash));
		memcpy(key, k, sizeof(key));
	}
	wrong = 0;
	wait_until = 0;
	_lock_release(&lock);
	if (want || was) {
		changes++;
		ESP_LOGI(TAG, "the web pages' password is %s", want ? "set" : "off");
	}
	return true;
}

int web_auth_try(const char *password)
{
	uint8_t s[sizeof(salt)], want[sizeof(hash)], got[sizeof(hash)];
	_lock_acquire(&lock);
	load();
	bool is = on, waiting = wrong >= TRIES && esp_timer_get_time() < wait_until;
	memcpy(s, salt, sizeof(s));
	memcpy(want, hash, sizeof(want));
	_lock_release(&lock);
	if (!is) return WEB_AUTH_OK;
	if (waiting) return WEB_AUTH_WAIT;
	bool right = strlen(password) <= WEB_AUTH_MAX && derive(password, s, got) && same(got, want, sizeof(want));
	_lock_acquire(&lock);
	if (right) {
		wrong = 0;
	} else if (++wrong >= TRIES) {
		wait_until = esp_timer_get_time() + WAIT_US;
		ESP_LOGW(TAG, "%d wrong passwords: no more tries for a minute", wrong);
	}
	_lock_release(&lock);
	return right ? WEB_AUTH_OK : WEB_AUTH_WRONG;
}

static int unhex(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

bool web_auth_ok(httpd_req_t *req)
{
	uint8_t k[sizeof(key)], got[sizeof(key)];
	_lock_acquire(&lock);
	load();
	bool is = on;
	memcpy(k, key, sizeof(k));
	_lock_release(&lock);
	if (!is) return true;
	char hex[sizeof(key) * 2 + 1];
	size_t size = sizeof(hex);
	if (httpd_req_get_cookie_val(req, COOKIE, hex, &size) != ESP_OK || strlen(hex) != sizeof(key) * 2) return false;
	for (size_t i = 0; i < sizeof(key); i++) {
		int hi = unhex(hex[i * 2]), lo = unhex(hex[i * 2 + 1]);
		if (hi < 0 || lo < 0) return false;
		got[i] = (uint8_t)(hi << 4 | lo);
	}
	return same(got, k, sizeof(k));
}

bool web_auth_gate(httpd_req_t *req)
{
	if (web_auth_ok(req)) return true;
	httpd_resp_set_status(req, "401 Unauthorized");
	httpd_resp_set_type(req, "text/plain");
	httpd_resp_set_hdr(req, "Cache-Control", "no-store");
	httpd_resp_sendstr(req, "Sign in first.");
	return false;
}

void web_auth_cookie(httpd_req_t *req, bool in)
{
	/* The server keeps the pointer until the reply is sent, and runs one
	 * request at a time */
	static char cookie[sizeof(key) * 2 + 80];
	if (in) {
		char hex[sizeof(key) * 2 + 1];
		_lock_acquire(&lock);
		for (size_t i = 0; i < sizeof(key); i++) snprintf(hex + i * 2, 3, "%02x", key[i]);
		_lock_release(&lock);
		/* A year. Lax: other sites' pages can't make this browser post here */
		snprintf(cookie, sizeof(cookie), COOKIE "=%s; Path=/; Max-Age=31536000; HttpOnly; SameSite=Lax", hex);
	} else {
		snprintf(cookie, sizeof(cookie), COOKIE "=; Path=/; Max-Age=0; HttpOnly; SameSite=Lax");
	}
	httpd_resp_set_hdr(req, "Set-Cookie", cookie);
}
