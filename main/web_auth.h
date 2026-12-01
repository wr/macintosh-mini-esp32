/*
 * web_auth.h - the web pages' password
 *
 * Off unless the owner sets one. With one set, a browser signs in once and
 * keeps a cookie; every page and request but signing in asks for it. Holding
 * the left button for 10 seconds, or Maclock Setup in Mac OS, turns it off.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WEB_AUTH_MAX 64	/* the longest password, in bytes */

bool web_auth_on(void);	/* a password is set */
/* Sets the password, or with NULL or "" turns it off. Either way every browser
 * is signed out. False if it couldn't be saved. */
bool web_auth_set(const char *password);
/* Counts up each time the password is set or turned off, so a page's open
 * connection from before can be told from one made since */
uint32_t web_auth_changes(void);

enum { WEB_AUTH_OK, WEB_AUTH_WRONG, WEB_AUTH_WAIT };
/* A password typed at the sign-in page. After 5 wrong ones in a row nothing is
 * tried for a minute: WEB_AUTH_WAIT. */
int web_auth_try(const char *password);

bool web_auth_ok(httpd_req_t *req);	/* no password is set, or this browser has signed in */
/* web_auth_ok, or answers 401 and returns false: the handler then returns
 * ESP_FAIL, which closes the connection with whatever the browser was sending */
bool web_auth_gate(httpd_req_t *req);
/* With the reply to req, signs its browser in or out. Call before sending. */
void web_auth_cookie(httpd_req_t *req, bool in);

#ifdef __cplusplus
}
#endif
