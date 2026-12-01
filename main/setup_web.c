/*
 * setup_web.c - the setup pages a phone or computer opens, and the
 * hotspot's name server
 *
 * Each page is one Platinum window (web_style.css). Which page "/" shows
 * follows what the Mini still needs: Wi-Fi (on the hotspot), the card, a
 * disk, the ROM, then settings. Once the Mac is running, "/" is its screen
 * beside the settings, on the home network at the Mini's address or its
 * name (macintosh-mini unless the owner changed it) .local.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "setup.h"
#include "audio_esp32.h"
#include "board.h"
#include "disks.h"
#include "disks_web.h"
#include "downloads.h"
#include "mac_busy.h"
#include "mac_link.h"
#include "mac_pause.h"
#include "net.h"
#include "settings.h"
#include "tz_zones.h"
#include "update.h"
#include "web_auth.h"
#include "web_screen.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mdns.h"

static const char *TAG = "setup-web";

#define HOTSPOT_IP "192.168.4.1"
#define ROM_MAX (8 * 1024 * 1024)
#define GUIDE "Need a ROM? <a href=\"https://www.redundantrobot.com/sheepshaver\">Redundant Robot's emulator guide</a> explains which one to use and where to find it. The <b>Performa ROM</b> works best."

/* ---------------------------------------------------------------- building pages */

typedef struct {
	char *p;
	size_t len, cap;
} page_t;

static void put(page_t *b, const char *fmt, ...)
{
	va_list ap;
	for (;;) {
		va_start(ap, fmt);
		int n = vsnprintf(b->p + b->len, b->cap - b->len, fmt, ap);
		va_end(ap);
		if (n < 0) return;
		if (b->len + n < b->cap) {
			b->len += n;
			return;
		}
		size_t cap = (b->cap + n) * 2;
		char *p = heap_caps_realloc(b->p, cap, MALLOC_CAP_SPIRAM);
		if (!p) return;
		b->p = p, b->cap = cap;
	}
}

static void put_esc(page_t *b, const char *s)
{
	for (; *s; s++) {
		switch (*s) {
		case '<': put(b, "&lt;"); break;
		case '>': put(b, "&gt;"); break;
		case '&': put(b, "&amp;"); break;
		case '"': put(b, "&quot;"); break;
		case '\'': put(b, "&#39;"); break;
		default: put(b, "%c", *s);
		}
	}
}

/* s as a JSON string, quotes included */
static void put_json(page_t *b, const char *s)
{
	put(b, "\"");
	for (; *s; s++) {
		if (*s == '"' || *s == '\\') put(b, "\\%c", *s);
		else if ((unsigned char)*s < 0x20) put(b, "\\u%04x", *s);
		else put(b, "%c", *s);
	}
	put(b, "\"");
}

extern const char STYLE[] asm("_binary_web_style_css_start");	/* every page's look */

static void page_alloc(page_t *b)
{
	b->cap = 8192;
	b->len = 0;
	b->p = heap_caps_malloc(b->cap, MALLOC_CAP_SPIRAM);
	if (!b->p) b->p = malloc(b->cap = 2048);
	if (!b->p) abort();	/* no memory at all: restart rather than serve nothing */
	b->p[0] = 0;
}

static void page_start(page_t *b, const char *title, const char *head_extra)
{
	page_alloc(b);
	put(b, "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
	       "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
	       "<meta name=\"color-scheme\" content=\"light\"><link rel=\"icon\" type=\"image/png\" href=\"/favicon.png\">%s<title>", head_extra ? head_extra : "");
	put_esc(b, title);
	put(b, "</title><style>%s</style></head><body><div class=\"win\"><div class=\"bar\"><h1>", STYLE);
	put_esc(b, title);
	put(b, "</h1></div><div class=\"body\">");
}

static esp_err_t send_page(httpd_req_t *req, page_t *b)
{
	httpd_resp_set_type(req, "text/html; charset=utf-8");
	httpd_resp_set_hdr(req, "Cache-Control", "no-store");
	esp_err_t err = httpd_resp_send(req, b->p, b->len);
	free(b->p);
	return err;
}

static esp_err_t page_send(httpd_req_t *req, page_t *b)
{
	put(b, "</div></div></body></html>");
	return send_page(req, b);
}

static void put_error(page_t *b, const char *msg)
{
	if (!msg || !msg[0]) return;
	put(b, "<div class=\"err\">");
	put_esc(b, msg);
	put(b, "</div>");
}

/* A toast at the top of the page (web_style.css): a note goes by itself, a
 * problem stays until it's closed */
static void put_toast(page_t *b, const char *note, const char *problem)
{
	if (problem && problem[0]) {
		put(b, "<div class=\"toast bad\" role=\"alert\"><span>");
		put_esc(b, problem);
		put(b, "</span><button class=\"x\" type=\"button\" aria-label=\"Close\">&times;</button></div>");
	} else if (note && note[0]) {
		put(b, "<div class=\"toast ok\" role=\"status\"><span>");
		put_esc(b, note);
		put(b, "</span></div>");
	}
}

/* ---------------------------------------------------------------- forms */

static int unhex(char c) { return isdigit((unsigned char)c) ? c - '0' : (tolower((unsigned char)c) - 'a' + 10) & 15; }

/* Value of key in an application/x-www-form-urlencoded body, decoded */
static bool form_get(const char *body, const char *key, char *out, size_t size)
{
	size_t klen = strlen(key);
	for (const char *p = body; p && *p; p = strchr(p, '&') ? strchr(p, '&') + 1 : NULL) {
		if (strncmp(p, key, klen) || p[klen] != '=') continue;
		const char *v = p + klen + 1;
		size_t n = 0;
		while (*v && *v != '&' && n + 1 < size) {
			if (*v == '+') out[n++] = ' ', v++;
			else if (*v == '%' && v[1] && v[2]) out[n++] = (char)(unhex(v[1]) << 4 | unhex(v[2])), v += 3;
			else out[n++] = *v++;
		}
		out[n] = 0;
		return true;
	}
	if (size) out[0] = 0;
	return false;
}

/* The whole request body, NUL-terminated, in PSRAM. Caller frees. */
static char *read_body(httpd_req_t *req, size_t max, size_t *len)
{
	if (req->content_len > max) return NULL;
	char *buf = heap_caps_malloc(req->content_len + 1, MALLOC_CAP_SPIRAM);
	if (!buf) return NULL;
	size_t got = 0;
	int timeouts = 0;
	while (got < req->content_len) {
		int n = httpd_req_recv(req, buf + got, req->content_len - got);
		if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) continue;	/* a stalled sender mustn't hold up every page */
		if (n <= 0) {
			free(buf);
			return NULL;
		}
		got += n;
	}
	buf[got] = 0;
	if (len) *len = got;
	return buf;
}

char *web_read_body(httpd_req_t *req, size_t max, size_t *len) { return read_body(req, max, len); }
bool web_form_get(const char *body, const char *key, char *out, size_t size) { return form_get(body, key, out, size); }

static esp_err_t redirect(httpd_req_t *req, const char *to)
{
	httpd_resp_set_status(req, "303 See Other");
	httpd_resp_set_hdr(req, "Location", to);
	httpd_resp_set_hdr(req, "Cache-Control", "no-store");
	return httpd_resp_send(req, NULL, 0);
}

/* ---------------------------------------------------------------- pages */

static char networks[16][33];
static int network_count;

static int64_t scanned_at;

void setup_web_scan(void)
{
	network_count = net_scan(networks, 16);
	scanned_at = esp_timer_get_time();
}

static esp_err_t wifi_page(httpd_req_t *req, const char *error)
{
	/* Scanning hops channels and can drop the phone for a moment; not too often */
	if (!scanned_at || esp_timer_get_time() - scanned_at > 30000000) setup_web_scan();
	page_t b;
	page_start(&b, "Set up Wi-Fi", NULL);
	put_error(&b, error);
	put(&b, "<form method=\"post\" action=\"/connect\"><label for=\"n\">Your Wi-Fi network</label><select id=\"n\" name=\"network\">");
	for (int i = 0; i < network_count; i++) {
		/* value= too: browsers trim spaces from an option's text */
		put(&b, "<option value=\"");
		put_esc(&b, networks[i]);
		put(&b, "\">");
		put_esc(&b, networks[i]);
		put(&b, "</option>");
	}
	put(&b, "<option value=\"\">Other…</option></select><div id=\"otherbox\"%s>"
	        "<label for=\"o\">Network name</label>"
	        "<input id=\"o\" name=\"other\" autocapitalize=\"off\" autocorrect=\"off\" spellcheck=\"false\"></div>"
	        "<label for=\"p\">Wi-Fi password</label><input id=\"p\" name=\"password\" type=\"password\" autocomplete=\"off\">"
	        "<input type=\"hidden\" name=\"tz\" id=\"tz\"><div class=\"acts\"><button class=\"dflt\" type=\"submit\">Connect</button></div></form>"
	        "<script>try{document.getElementById(\"tz\").value=Intl.DateTimeFormat().resolvedOptions().timeZone||\"\"}catch(e){}"
	        "var n=document.getElementById(\"n\"),b=document.getElementById(\"otherbox\");"
	        "function other(){b.hidden=n.value!==\"\";if(!b.hidden)document.getElementById(\"o\").focus()}"
	        "n.onchange=other;b.hidden=n.value!==\"\";</script>",
	    network_count ? " hidden" : "");
	return page_send(req, &b);
}

static esp_err_t connecting_page(httpd_req_t *req)
{
	page_t b;
	page_start(&b, "Connecting…", "<meta http-equiv=\"refresh\" content=\"6\">");
	put(&b, "<p>Joining <b>");
	put_esc(&b, setup_state.join_ssid);
	put(&b, "</b>…</p><p>This setup network goes away once your Mini is connected. Your phone goes back to your own Wi-Fi.</p>"
	        "<p>Then scan the new code on the Mini's screen.</p>");
	return page_send(req, &b);
}

static esp_err_t erase_page(httpd_req_t *req, const char *error)
{
	page_t b;
	page_start(&b, "Erase the card?", NULL);
	put_error(&b, error);
	put(&b, "<div class=\"err\">The card in your Mini can't be used as it is.</div>"
	        "<p>To use it, the Mini erases it and sets it up for Mac OS 8.1. Everything on it now will be lost.</p>"
	        "<p class=\"small\">Card: %llu GB, set up as %s.</p>"
	        "<form method=\"post\" action=\"/erase\"><div class=\"acts\"><a href=\"/other-card\">Use a different card</a>"
	        "<button class=\"dflt\" type=\"submit\">Erase the card</button></div></form>",
	    (unsigned long long)((board_card_size_mb() + 512) / 1024), board_card_format_name());
	return page_send(req, &b);
}

static esp_err_t other_card_page(httpd_req_t *req)
{
	page_t b;
	page_start(&b, "Use a different card", NULL);
	put(&b, "<p>Turn the Mini off with its right button, swap the card, and turn it on again.</p>"
	        "<p>Any microSD card of 2 GB or more works. A card that's already set up for a PC or Mac (FAT32) keeps what's on it.</p>"
	        "<p><a href=\"/\">Back</a></p>");
	return page_send(req, &b);
}

static esp_err_t rom_page(httpd_req_t *req, const char *error)
{
	page_t b;
	page_start(&b, "Add a ROM", NULL);
	put_error(&b, error);
	put(&b, "<p class=\"small\">" GUIDE "</p>"
	        "<label for=\"f\">Upload the ROM (or the .zip you downloaded)</label><input id=\"f\" type=\"file\">"
	        "<div class=\"acts\"><button id=\"up\" type=\"button\">Use this file</button></div><p class=\"or\" style=\"margin:12px 0\">or</p>"
	        "<form method=\"post\" action=\"/rom-url\"><label for=\"u\">Paste its download link</label>"
	        "<input id=\"u\" name=\"url\" type=\"url\" inputmode=\"url\" autocapitalize=\"off\" autocorrect=\"off\" spellcheck=\"false\" placeholder=\"https://…\">"
	        "<div class=\"acts\"><button type=\"submit\">Download it</button></div></form>"
	        "<script>document.getElementById(\"up\").onclick=async function(){"
	        "var f=document.getElementById(\"f\").files[0];if(!f)return;"
	        "this.disabled=true;this.textContent=\"Checking…\";"
	        "var r=await fetch(\"/rom\",{method:\"POST\",body:f});"
	        "document.open();document.write(await r.text());document.close();}</script>");
	return page_send(req, &b);
}

extern const char web_disks_js[] asm("_binary_web_disks_js_start");

/* Setup asks which disk before the ROM, so ours downloads meanwhile */
static esp_err_t disk_choice_page(httpd_req_t *req)
{
	page_t b;
	page_start(&b, "Choose a disk", NULL);
	put(&b, "<p>Your Mac needs a startup disk: a disk image with its system software on it.</p>"
	        "<form method=\"post\" action=\"/disk-choice\"><div class=\"well\">"
	        "<button class=\"opt\" name=\"choice\" value=\"ours\" type=\"submit\"><span class=\"t\"><b>Mac OS 8.1<span class=\"tag\">Recommended</span></b>"
	        "<span class=\"d\">Our disk, set up for the Mini. It downloads by itself while you add a ROM.</span></span></button>"
	        "<button class=\"opt\" name=\"choice\" value=\"own\" type=\"submit\"><span class=\"t\"><b>My own disk</b>"
	        "<span class=\"d\">A Mac disk image from your phone or computer, or a download link.</span></span></button></div></form>"
	        "<p class=\"small\" style=\"margin:12px 0 0\">You can add more disks, or switch, later on the Mini's web page.</p>");
	return page_send(req, &b);
}

static esp_err_t own_disk_page(httpd_req_t *req)
{
	page_t b;
	page_start(&b, "Add your disk", NULL);
	if (disk_job.state == JOB_FAILED && (disk_job.kind == JOB_UPLOAD || disk_job.kind == JOB_LINK))
		put_error(&b, disk_job.why);
	else if (disk_job.state == JOB_DONE && (disk_job.kind == JOB_UPLOAD || disk_job.kind == JOB_LINK))
		put_error(&b, "That disk can't start up the Mac: it has no System Folder. Add one that can, or use Mac OS 8.1.");
	put(&b, "<p>Your Mac starts up from the disk you add here.</p><div id=\"add\"></div>"
	        "<form method=\"post\" action=\"/disk-choice\"><p class=\"small\" style=\"margin:16px 0 0\">"
	        "<button class=\"linkbtn\" name=\"choice\" value=\"ours\" type=\"submit\">Use Mac OS 8.1 instead</button></p></form>"
	        "<script>%s\nMiniDisks.setupAdd(document.getElementById(\"add\"));</script>",
	    web_disks_js);
	return page_send(req, &b);
}

/* "10:00 PM" */
static void time_text(char *out, size_t size, int minutes)
{
	int h = minutes / 60 % 24;
	snprintf(out, size, "%d:%02d %s", h % 12 ? h % 12 : 12, minutes % 60, h < 12 ? "AM" : "PM");
}

/* A menu of dimming times like the control panel's: sunset (or sunrise) first,
 * then every half hour from start, and the chosen time if it's between them */
static void put_dim_menu(page_t *b, const char *id, const char *name, const char *label, int value, int sun,
                         const char *sun_name, int start, bool sun_known)
{
	char t[12];
	put(b, "<select id=\"%s\" name=\"%s\"%s%s%s><option value=\"%s\"%s%s>%s</option><option disabled>&#8212;&#8212;</option>",
	    id, name, label ? " aria-label=\"" : "", label ? label : "", label ? "\"" : "", sun == DIM_SUNSET ? "sunset" : "sunrise",
	    value == sun ? " selected" : "", sun_known ? "" : " disabled", sun_name);
	for (int i = 0; i < 48; i++) {
		int m = (start + i * 30) % (24 * 60);
		time_text(t, sizeof(t), m);
		put(b, "<option value=\"%d\"%s>%s</option>", m, value == m ? " selected" : "", t);
		if (value != sun && value % 30 && value / 30 * 30 == m) {
			time_text(t, sizeof(t), value);
			put(b, "<option value=\"%d\" selected>%s</option>", value, t);
		}
	}
	put(b, "</select>");
}

/* The line under the dimming: tonight's times, and the dial */
static void dim_note(char *out, size_t size, const settings_t *s)
{
	int sunset, sunrise;
	out[0] = 0;
	if ((s->dim_from == DIM_SUNSET || s->dim_until == DIM_SUNRISE) && settings_sun_times(s->tz_name, &sunset, &sunrise)) {
		char from[12], until[12];
		time_text(from, sizeof(from), s->dim_from == DIM_SUNSET ? sunset : s->dim_from);
		time_text(until, sizeof(until), s->dim_until == DIM_SUNRISE ? sunrise : s->dim_until);
		snprintf(out, size, "Tonight %s to %s. ", from, until);
	}
	strlcat(out, "Turn the dial to override the schedule.", size);
}

extern const char web_settings_js[] asm("_binary_web_settings_js_start");

#define PLAY_ICON "<svg width=\"7\" height=\"8\" viewBox=\"0 0 7 8\" aria-hidden=\"true\"><path d=\"M0 0l7 4-7 4z\" fill=\"currentColor\"/></svg>"

#define NAME_ERROR "The name didn't change. Use up to 32 letters, numbers and hyphens, with no hyphen at either end. " \
                   "The other settings were saved."

#define PW_NOTE "Asked for when this page is opened. It crosses your Wi-Fi as typed, so don't reuse one from somewhere else."

/* The settings form, in a window's body: two group boxes of rows, as in a
 * control panel, the second titled by its checkbox. Starting: during setup,
 * where saving goes on to the next page; otherwise it saves in place
 * (web_settings.js). version: the Mini's version beside Save (the Mac's page
 * has it in System Stats instead). How the last save went is a toast;
 * bad_name is a name that wasn't taken, shown again to be put right.
 * The last row is the web page password (web_auth.h), named as Maclock Setup
 * names it: On or Off and a button for its dialog, which sets it or turns it
 * off there and then (/password), apart from Save. */
static void put_settings(page_t *b, bool starting, bool version, const char *note, const char *bad_name)
{
	settings_t s;
	settings_load(&s);
	bool pw = web_auth_on();
	put_toast(b, note, bad_name ? NAME_ERROR : NULL);
	put(b, "<p id=\"said\" class=\"vh\" role=\"status\"></p>"	/* what web_settings.js's notes say, read out */
	       "<form id=\"sform\" method=\"post\" action=\"/settings\"%s><div class=\"grp\">"
	       "<div class=\"r\"><label for=\"h\">Name</label><span class=\"v\"><input id=\"h\" name=\"hostname\" type=\"text\"%s value=\"",
	    starting ? "" : " data-live", bad_name ? " class=\"bad\" aria-invalid=\"true\"" : "");
	put_esc(b, bad_name ? bad_name : s.hostname);
	put(b, "\" maxlength=\"%d\" autocapitalize=\"off\" autocorrect=\"off\" autocomplete=\"off\" spellcheck=\"false\">"
	       "<span class=\"sfx\">.local</span></span></div>"
	       "<div class=\"r\"><label for=\"c\">Startup chime</label><span class=\"v\"><select id=\"c\" name=\"chime\">",
	    SETTINGS_NAME_MAX);
	for (int i = 0; settings_chimes[i].name; i++) {
		put(b, "<option value=\"%s\"%s>%s</option>", settings_chimes[i].file,
		    strcmp(s.chime, settings_chimes[i].file) == 0 ? " selected" : "", settings_chimes[i].name);
	}
	put(b, "<option value=\"\"%s>None</option></select><button id=\"play\" class=\"icon\" type=\"button\" aria-label=\"Play\">"
	       PLAY_ICON "</button></span></div>",
	    s.chime[0] ? "" : " selected");

	put(b, "<div class=\"r\"><label for=\"z\">Time zone</label><span class=\"v\"><select id=\"z\" name=\"tz\">");
	for (size_t i = 0; i < sizeof(tz_zones) / sizeof(tz_zones[0]); i++) {
		put(b, "<option%s>%s</option>", strcmp(s.tz_name, tz_zones[i][0]) == 0 ? " selected" : "", tz_zones[i][0]);
	}
	put(b, "</select></span></div><div class=\"r\"><span>Web page password</span><span class=\"v\">"
	       "<span class=\"muted\" id=\"pwstate\">%s</span><button id=\"pwset\" type=\"button\">%s</button></span></div></div>",
	    pw ? "On" : "Off", pw ? "Change\u2026" : "Set\u2026");

	bool place = settings_tz_has_place(s.tz_name);
	put(b, "<fieldset class=\"grp\"><legend><label class=\"check\"><input id=\"d\" name=\"dim_on\" type=\"checkbox\" value=\"1\"%s>"
	       "Dim at night</label></legend><div class=\"r\"><label for=\"f1\">From</label><span class=\"v\">",
	    s.dim_on ? " checked" : "");
	put_dim_menu(b, "f1", "dim_from", NULL, s.dim_from, DIM_SUNSET, "Sunset", 12 * 60, place);
	put(b, "<span class=\"muted\">to</span>");
	put_dim_menu(b, "f2", "dim_until", "Until", s.dim_until, DIM_SUNRISE, "Sunrise", 0, place);
	put(b, "</span></div><div class=\"r\"><label for=\"l\">How dim</label><span class=\"v\"><span class=\"muted\">Off</span>"
	       "<input id=\"l\" name=\"dim_level\" type=\"range\" min=\"0\" max=\"100\" value=\"%d\" style=\"--f:%d.%02d\"></span></div>"
	       "<p class=\"gnote\" id=\"gnote\">",
	    s.dim_level, s.dim_level / 100, s.dim_level % 100);
	char note_text[120];
	dim_note(note_text, sizeof(note_text), &s);
	put(b, "%s</p></fieldset><div class=\"foot\">", note_text);
	if (version) put(b, "<span class=\"muted\">Version %s</span>", update_version());
	/* In a span: the foot pushes its own buttons to the right */
	put(b, "<span><button id=\"out\" class=\"linkbtn\" type=\"button\"%s>Sign Out</button></span>", pw && !starting ? "" : " hidden");
	put(b, "<button class=\"dflt\" type=\"submit\">%s</button></div>", starting ? "Start my Mac" : "Save");
	if (update_status[0]) put(b, "<p class=\"small\" style=\"margin:10px 0 0\">%s</p>", update_status);
	put(b, "</form>"
	       "<dialog id=\"pwd\" class=\"sheet\" aria-labelledby=\"pwt\"><div class=\"bar\"><h1 id=\"pwt\">Web Page Password</h1></div>"
	       "<form id=\"pwform\" class=\"body\"><div class=\"err\" id=\"pwerr\" hidden></div>"
	       "<label for=\"pw\" id=\"pwlabel\">%s</label>"
	       "<input id=\"pw\" type=\"password\" maxlength=\"%d\" autocomplete=\"new-password\">"
	       "<p class=\"small\" style=\"margin:10px 0 0\">" PW_NOTE "</p>"
	       "<div class=\"acts\"><button id=\"pwoff\" type=\"button\" style=\"margin-right:auto\"%s>Turn Off</button>"
	       "<button id=\"pwno\" type=\"button\">Cancel</button><button class=\"dflt\" type=\"submit\">Set Password</button></div>"
	       "</form></dialog>",
	    pw ? "New password" : "Password", WEB_AUTH_MAX, pw ? "" : " hidden");
	put(b, "<script>"
	       /* Without a saved zone, start from the phone's own */
	       "%s%s</script>",
	    s.tz_name[0] ? "" : "try{var z=Intl.DateTimeFormat().resolvedOptions().timeZone,e=document.getElementById(\"z\");"
	                        "for(var i=0;i<e.options.length;i++)if(e.options[i].text===z)e.selectedIndex=i}catch(e){}",
	    web_settings_js);
}


static esp_err_t settings_page(httpd_req_t *req, bool starting, const char *note, const char *bad_name)
{
	page_t b;
	page_start(&b, "Settings", NULL);
	put_settings(&b, starting, true, note, bad_name);
	return page_send(req, &b);
}

/* Once the Mac runs: its screen beside the settings (web_screen.c, .js, .css) */
extern const char web_screen_js[] asm("_binary_web_screen_js_start");
extern const char web_screen_css[] asm("_binary_web_screen_css_start");

/* A 16 x 16 line icon in the text's colour; each button adds its strokes and </svg> */
#define ICON "<svg viewBox=\"0 0 16 16\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.5\" stroke-linecap=\"round\" " \
	"stroke-linejoin=\"round\" aria-hidden=\"true\">"

static esp_err_t mac_page(httpd_req_t *req, const char *note, const char *bad_name)
{
	page_t b;
	page_alloc(&b);
	put(&b, "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
	        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
	        "<meta name=\"color-scheme\" content=\"light\"><link rel=\"icon\" type=\"image/png\" href=\"/favicon.png\"><title>Macintosh Mini</title><style>%s%s</style></head><body>"
	        "<div id=\"desk\"><div id=\"mac\"><div class=\"bezel\">"
	        "<div id=\"shot\"><canvas id=\"scr\" width=\"640\" height=\"480\" tabindex=\"0\" aria-label=\"The Mac's screen\"></canvas>"
	        "<div id=\"pill\"></div></div><div class=\"chin\"><i id=\"led\"></i></div></div>"
	        /* The buttons under the screen, each with a line icon drawn for this page */
	        "<div class=\"tools\"><button id=\"restart\" type=\"button\">" ICON "<path d=\"M13.2 8.6A5.3 5.3 0 1 1 11.6 4\"/><path d=\"M12.2 1.6v2.9H9.3\"/></svg>"
	        "<span>Restart</span></button><button id=\"cmd\" type=\"button\">" ICON
	        "<path d=\"M6 6V4.3A1.8 1.8 0 1 0 4.3 6H11.7A1.8 1.8 0 1 0 10 4.3V11.7A1.8 1.8 0 1 0 11.7 10H4.3A1.8 1.8 0 1 0 6 11.7Z\"/></svg>"
	        "<span>Command</span></button><button id=\"fs\" type=\"button\">" ICON "<path d=\"M2.5 6V2.5H6M10 2.5h3.5V6M13.5 10v3.5H10M6 13.5H2.5V10\"/></svg>"
	        "<span>Full Screen</span></button><button id=\"kb\" type=\"button\">" ICON
	        "<rect x=\"1.5\" y=\"4\" width=\"13\" height=\"8.5\" rx=\"1.5\"/><path d=\"M4.5 7h.01M7 7h.01M9.5 7h.01M12 7h.01M5 9.8h6\"/></svg>"
	        "<span>Keyboard</span></button><button id=\"about\" type=\"button\">" ICON "<path d=\"M3 13.5V9M8 13.5V3M13 13.5V6.5\"/></svg>"
	        "<span>System Stats</span></button></div></div>"
	        "<div id=\"right\"><div class=\"win\" id=\"set\"><div class=\"bar\"><h1>Settings</h1></div><div class=\"body\">",
	    STYLE, web_screen_css);
	put_settings(&b, false, false, note, bad_name);
	put(&b, "</div></div><div class=\"win\" id=\"disks\"><div class=\"bar\"><h1>Disks</h1></div>"
	        "<div class=\"body\" id=\"dbody\"></div></div></div></div>"
	        "<input id=\"kbin\" autocapitalize=\"off\" autocorrect=\"off\" autocomplete=\"off\" spellcheck=\"false\" aria-hidden=\"true\">"
	        "<textarea id=\"clipin\" aria-hidden=\"true\" tabindex=\"-1\"></textarea>"
	        "<dialog id=\"ask\"><p>Restart your Mac? Anything not saved will be lost.</p>"
	        "<div class=\"acts\"><button id=\"no\" type=\"button\">Cancel</button><button id=\"yes\" class=\"dflt\" type=\"button\" autofocus>Restart</button></div></dialog>"
	        /* System Stats: web_screen.js fills it from /about.json while it's open. Two
	         * boxes: Mac OS, inside the emulator, and the ESP32 that runs it */
	        "<dialog id=\"aboutd\" class=\"about\" aria-labelledby=\"abt\"><div class=\"bar\"><h1 id=\"abt\">System Stats</h1></div><div class=\"body\">"
	        "<fieldset class=\"grp\"><legend>Mac OS</legend>"
	        "<div class=\"meter\"><div class=\"t\"><span>Processor <span class=\"muted\" id=\"a-cpu\"></span></span><span id=\"a-mbusy\"></span></div>"
	        "<div class=\"mbar\"><i id=\"a-mbusy-bar\"></i></div></div>"
	        "<div class=\"meter\"><div class=\"t\"><span>Memory</span><span id=\"a-mmem\"></span></div><div class=\"mbar\"><i id=\"a-mmem-bar\"></i></div></div>"
	        "</fieldset><fieldset class=\"grp\"><legend>ESP32</legend>"
	        "<div class=\"meter\"><div class=\"t\"><span>Processor</span><span id=\"a-ebusy\"></span></div><div class=\"mbar\"><i id=\"a-ebusy-bar\"></i></div></div>"
	        "<div class=\"meter\"><div class=\"t\"><span>Memory</span><span id=\"a-emem\"></span></div><div class=\"mbar\"><i id=\"a-emem-bar\"></i></div></div>"
	        "<div class=\"meter\"><div class=\"t\"><span>SD card</span><span id=\"a-sd\"></span></div><div class=\"mbar\"><i id=\"a-sd-bar\"></i></div></div>"
	        "<div class=\"r\"><span>Uptime</span><span class=\"v\" id=\"a-up\"></span></div>"
	        "<div class=\"r\"><span>Wi-Fi</span><span class=\"v\" id=\"a-wifi\"></span></div></fieldset>"
	        "<div class=\"foot\"><span class=\"muted\" id=\"a-ver\"></span><button id=\"aok\" class=\"dflt\" type=\"button\" autofocus>OK</button></div>"
	        "</div></dialog>"
	        "<script>%s</script><script>%s\nMiniDisks.window(document.getElementById(\"dbody\"));</script></body></html>",
	    web_screen_js, web_disks_js);
	return send_page(req, &b);
}

/* What a browser that hasn't signed in gets in place of every page */
static esp_err_t signin_page(httpd_req_t *req, const char *error)
{
	page_t b;
	page_start(&b, "Sign In", "<style>body .win{max-width:300px}</style>"	/* "body": it comes before the pages' own style */);
	put_error(&b, error);
	put(&b, "<form method=\"post\" action=\"/signin\"><input id=\"p\" name=\"password\" aria-label=\"Web page password\" type=\"password\" maxlength=\"%d\" autocomplete=\"current-password\" autofocus>"
	        "<div class=\"acts\"><button class=\"dflt\" type=\"submit\">Sign In</button></div></form>"
	        /* Opens downwards, in the window */
	        "<details class=\"more\"><summary>Forgot password?</summary>"
	        "<p class=\"small\">On the Mini, open Maclock Setup and turn off Web page password.</p>"
	        "<p class=\"small\">Or hold the Mini's left button for 10 seconds. That turns the password off and starts Wi-Fi setup again.</p>"
	        "</details>",
	    WEB_AUTH_MAX);
	return page_send(req, &b);
}

static esp_err_t all_set_page(httpd_req_t *req)
{
	page_t b;
	page_start(&b, "All set", setup_state.active ? "<meta http-equiv=\"refresh\" content=\"10\">" : NULL);
	if (!setup_state.active) {
		put(&b, "<p>Your Mac is running.</p>");
	} else if (!setup_state.disk_ok && setup_state.disk_choice == SETUP_DISK_OWN) {
		put(&b, "<p>Your Mac starts as soon as your disk has downloaded. Listen for the chime.</p>");
	} else if (!setup_state.disk_ok) {
		if (disk_progress >= 0)
			put(&b, "<p>Your Mac starts as soon as Mac OS 8.1 has finished downloading (%d%%). Listen for the chime.</p>", disk_progress);
		else
			put(&b, "<p>Your Mac starts as soon as Mac OS 8.1 has downloaded. Listen for the chime.</p>");
		put_error(&b, setup_state.disk_busy ? NULL : setup_state.disk_error);
	} else {
		put(&b, "<p>Your Mac is starting up: listen for the chime.</p>");
	}
	settings_t s;
	settings_load(&s);
	put(&b, "<p>To change these settings later, open this page on your home Wi-Fi:</p><p><b>");
	put_esc(&b, s.hostname);
	put(&b, ".local</b>");
	if (net_ip()) put(&b, "<br><span class=\"small\">or http://%s</span>", net_ip());
	put(&b, "</p><p class=\"small\">To join a different Wi-Fi network, hold the Mini's left button for 10 seconds. That turns off the web page password too.</p>");
	return page_send(req, &b);
}

static bool on_hotspot(httpd_req_t *req);

static esp_err_t joined_page(httpd_req_t *req)
{
	page_t b;
	page_start(&b, "Connected", NULL);
	put(&b, "<p>Your Mini is on <b>");
	put_esc(&b, setup_state.join_ssid);
	put(&b, "</b>.</p><p>Put your phone back on your own Wi-Fi, then scan the new code on the Mini's screen.</p>");
	return page_send(req, &b);
}

/* What "/" shows, given what the Mini still needs */
static esp_err_t home(httpd_req_t *req)
{
	if (on_hotspot(req) && setup_state.joined) return joined_page(req);
	if (setup_state.hotspot && !setup_state.joined) {
		if (setup_state.joining) return connecting_page(req);
		if (board_card_state() == CARD_UNUSABLE && !setup_state.erase_declined) return erase_page(req, NULL);
		return wifi_page(req, setup_state.join_error);
	}
	if (board_card_state() == CARD_UNUSABLE) return erase_page(req, NULL);
	if (setup_state.active && !setup_state.disk_ok && setup_state.disk_choice == SETUP_DISK_UNCHOSEN)
		return disk_choice_page(req);
	if (setup_state.active && setup_own_disk_needed()) return own_disk_page(req);
	if (setup_state.active && !setup_state.rom_ok) return rom_page(req, NULL);
	if (setup_state.active && setup_state.settings_needed && !setup_state.settings_done) return settings_page(req, true, NULL, NULL);
	if (setup_state.active) return all_set_page(req);
	if (web_screen_ready()) return mac_page(req, NULL, NULL);
	return settings_page(req, false, NULL, NULL);
}

/* ---------------------------------------------------------------- handlers */

/* A request that came in over the hotspot */
static bool on_hotspot(httpd_req_t *req)
{
	if (!setup_state.hotspot) return false;
	struct sockaddr_in local;
	socklen_t len = sizeof(local);
	if (getsockname(httpd_req_to_sockfd(req), (struct sockaddr *)&local, &len) != 0) return false;
	return (ntohl(local.sin_addr.s_addr) & 0xffffff00) == 0xc0a80400;	/* 192.168.4.x */
}

/* ...for some other address */
static bool from_hotspot(httpd_req_t *req)
{
	if (!on_hotspot(req)) return false;
	char host[64] = "";
	httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host));
	return strcmp(host, HOTSPOT_IP) != 0;
}

/* Signed in, or no password is set, or over the hotspot. The hotspot is only
 * up with no Wi-Fi saved or after the left button's 10 seconds, which turns the
 * password off too; its pages (join Wi-Fi, erase a card that can't be used)
 * stay open so a Mini with a password can always be put back on a network. */
static bool allowed(httpd_req_t *req) { return web_auth_ok(req) || on_hotspot(req); }

/* For the handlers the hotspot's pages use; the rest use web_auth_gate itself */
static bool gate(httpd_req_t *req) { return on_hotspot(req) || web_auth_gate(req); }

static esp_err_t on_get(httpd_req_t *req)
{
	/* On the hotspot, every address leads to the setup page: that's what makes phones open it */
	if (from_hotspot(req)) return redirect(req, "http://" HOTSPOT_IP "/");
	if (!allowed(req)) return strcmp(req->uri, "/") == 0 ? signin_page(req, NULL) : redirect(req, "/");
	if (strcmp(req->uri, "/other-card") == 0) {
		setup_state.erase_declined = true;
		return other_card_page(req);
	}
	if (strcmp(req->uri, "/") != 0 && strncmp(req->uri, "/?", 2) != 0) return redirect(req, "/");
	/* Saved under a new name: the page moved to it, and says so there */
	if (strcmp(req->uri, "/?saved") == 0 && !setup_state.active && !setup_state.hotspot)
		return web_screen_ready() ? mac_page(req, "Saved", NULL) : settings_page(req, false, "Saved", NULL);
	return home(req);
}

static esp_err_t on_connect(httpd_req_t *req)
{
	if (!gate(req)) return ESP_FAIL;
	char *body = read_body(req, 4096, NULL);
	if (!body) return redirect(req, "/");
	char network[64], other[64], password[80], tz[64];
	form_get(body, "network", network, sizeof(network));
	form_get(body, "other", other, sizeof(other));
	form_get(body, "password", password, sizeof(password));
	form_get(body, "tz", tz, sizeof(tz));
	free(body);
	const char *ssid = network[0] ? network : other;
	if (!ssid[0] || strlen(ssid) > 32 || strlen(password) > 64) return wifi_page(req, "Pick a network, or type its name.");
	if (tz[0]) settings_set_timezone(tz);
	strlcpy(setup_state.join_ssid, ssid, sizeof(setup_state.join_ssid));
	strlcpy(setup_state.join_pass, password, sizeof(setup_state.join_pass));
	setup_state.join_error[0] = 0;
	net_try_network(setup_state.join_ssid, setup_state.join_pass);
	setup_state.joining = true;	/* after the switch, so the old network can't count as joined */
	return connecting_page(req);
}

static esp_err_t on_disk_choice(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	char *body = read_body(req, 1024, NULL);
	char choice[8] = "";
	if (body) form_get(body, "choice", choice, sizeof(choice));
	free(body);
	if (setup_state.active && !setup_state.disk_ok) {
		if (strcmp(choice, "ours") == 0) setup_state.disk_choice = SETUP_DISK_OURS;
		else if (strcmp(choice, "own") == 0 && setup_state.disk_choice != SETUP_DISK_OURS) setup_state.disk_choice = SETUP_DISK_OWN;
	}
	return redirect(req, "/");
}

static esp_err_t on_erase(httpd_req_t *req)
{
	if (!gate(req)) return ESP_FAIL;
	char *body = read_body(req, 1024, NULL);
	free(body);
	if (board_card_state() == CARD_UNUSABLE && !board_card_erase())
		return erase_page(req, "The Mini couldn't erase this card. Try a different one.");
	return redirect(req, "/");
}

static esp_err_t save_rom(httpd_req_t *req, const uint8_t *data, size_t len)
{
	const uint8_t *rom;
	size_t rom_len;
	char why[120];
	if (!rom_extract(data, len, &rom, &rom_len, why, sizeof(why))) return rom_page(req, why);
	FILE *f = fopen(BOARD_CARD_DIR "/ROM.part", "wb");
	bool ok = f && fwrite(rom, 1, rom_len, f) == rom_len;
	if (f) ok = fclose(f) == 0 && ok;
	if (rom != data) free((void *)rom);
	if (ok) {
		unlink(BOARD_CARD_DIR "/ROM");
		ok = rename(BOARD_CARD_DIR "/ROM.part", BOARD_CARD_DIR "/ROM") == 0;
	}
	if (!ok) return rom_page(req, "The Mini couldn't write the ROM to its card.");
	ESP_LOGI(TAG, "ROM saved (%u KB)", (unsigned)(rom_len / 1024));
	setup_state.rom_ok = true;
	return home(req);
}

static esp_err_t on_rom(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	if (req->content_len > ROM_MAX) return rom_page(req, "That file is too big to be a ROM.");
	size_t len;
	char *data = read_body(req, ROM_MAX, &len);
	if (!data) return rom_page(req, "The upload didn't finish. Try again.");
	esp_err_t err = save_rom(req, (uint8_t *)data, len);
	free(data);
	return err;
}

static esp_err_t on_rom_url(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	char *body = read_body(req, 4096, NULL);
	if (!body) return redirect(req, "/");
	char url[600];
	form_get(body, "url", url, sizeof(url));
	free(body);
	if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return rom_page(req, "That isn't a web address.");
	uint8_t *data;
	size_t len;
	char why[120] = "";
	if (!download_to_memory(url, ROM_MAX, &data, &len, why, sizeof(why))) return rom_page(req, why);
	esp_err_t err = save_rom(req, data, len);
	free(data);
	return err;
}

/* "sunset" or "sunrise" (whichever sun is), minutes after midnight, or "22:00" */
static int parse_time(const char *t, int sun, int fallback)
{
	int h, m;
	if (strcmp(t, sun == DIM_SUNSET ? "sunset" : "sunrise") == 0) return sun;
	if (sscanf(t, "%d:%d", &h, &m) == 2) return h >= 0 && h < 24 && m >= 0 && m < 60 ? h * 60 + m : fallback;
	if (sscanf(t, "%d", &m) == 1) return m >= 0 && m < 24 * 60 ? m : fallback;
	return fallback;
}

static esp_err_t on_settings(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	char *body = read_body(req, 4096, NULL);
	if (!body) return redirect(req, "/");
	settings_t s;
	settings_load(&s);
	char v[64], old[sizeof(s.hostname)], name[sizeof(s.hostname)], typed[sizeof(s.hostname)];
	strlcpy(old, s.hostname, sizeof(old));
	const char *bad_name = NULL;	/* the name as typed, when it can't be used */
	if (form_get(body, "hostname", name, sizeof(name))) {
		strlcpy(typed, name, sizeof(typed));
		if (settings_hostname_clean(name)) strlcpy(s.hostname, name, sizeof(s.hostname));
		else bad_name = typed;
	}
	form_get(body, "chime", s.chime, sizeof(s.chime));
	if (form_get(body, "tz", v, sizeof(v)) && settings_tz_rule(v)) strlcpy(s.tz_name, v, sizeof(s.tz_name));
	s.dim_on = form_get(body, "dim_on", v, sizeof(v));
	if (form_get(body, "dim_from", v, sizeof(v))) s.dim_from = parse_time(v, DIM_SUNSET, s.dim_from);
	if (form_get(body, "dim_until", v, sizeof(v))) s.dim_until = parse_time(v, DIM_SUNRISE, s.dim_until);
	if (form_get(body, "dim_level", v, sizeof(v))) {
		int l = atoi(v);
		s.dim_level = l < 0 ? 0 : l > 100 ? 100 : l;
	}
	free(body);
	char why[120] = "";
	bool known = !s.chime[0];
	for (int i = 0; settings_chimes[i].name && !known; i++) known = strcmp(settings_chimes[i].file, s.chime) == 0;
	if (!known) s.chime[0] = 0;
	if (s.chime[0] && !settings_fetch_chime(s.chime, why, sizeof(why))) ESP_LOGW(TAG, "chime: %s", why);
	settings_save(&s);
	bool renamed = strcmp(old, s.hostname) != 0;
	if (renamed) setup_web_name(s.hostname);
	if (setup_state.active && !bad_name) {
		setup_state.settings_done = true;
		return all_set_page(req);
	}
	if (setup_state.active) return settings_page(req, true, NULL, bad_name);
	/* Opened by its old name: that name is gone, so go to the new one */
	char host[80] = "", was[80];
	httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host));
	char *colon = strchr(host, ':');
	if (colon) *colon = 0;
	snprintf(was, sizeof(was), "%s.local", old);
	char to[96] = "";
	if (renamed && strcasecmp(host, was) == 0) {
		vTaskDelay(pdMS_TO_TICKS(1500));	/* the new name is announced before the browser looks it up */
		snprintf(to, sizeof(to), "http://%s.local/?saved", s.hostname);
	}
	/* Saved in place (web_settings.js): say how it went, and what changed on the page */
	char accept[64] = "";
	httpd_req_get_hdr_value_str(req, "Accept", accept, sizeof(accept));
	if (strstr(accept, "application/json")) {
		page_t b;
		page_alloc(&b);
		char note_text[120];
		dim_note(note_text, sizeof(note_text), &s);
		put(&b, "{\"hostname\":");
		put_json(&b, s.hostname);
		put(&b, ",\"note\":");
		put_json(&b, note_text);
		if (to[0]) {
			put(&b, ",\"go\":");
			put_json(&b, to);
		}
		if (bad_name) put(&b, ",\"error\":\"%s\"", NAME_ERROR);
		put(&b, "}");
		httpd_resp_set_type(req, "application/json");
		httpd_resp_set_hdr(req, "Cache-Control", "no-store");
		esp_err_t err = httpd_resp_send(req, b.p, b.len);
		free(b.p);
		return err;
	}
	if (to[0]) return redirect(req, to);
	const char *note = bad_name ? NULL : "Saved";
	if (web_screen_ready()) return mac_page(req, note, bad_name);
	return settings_page(req, false, note, bad_name);
}

/* The password's dialog: pw sets it, off turns it off. The browser that set it
 * stays signed in; every other one signs in again. */
static esp_err_t on_password(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	char *body = read_body(req, 1024, NULL);
	char pw[WEB_AUTH_MAX + 8] = "", off[4] = "";
	if (body) form_get(body, "pw", pw, sizeof(pw)), form_get(body, "off", off, sizeof(off));
	free(body);
	const char *error = NULL;
	if (off[0]) {
		if (!web_auth_set(NULL)) error = "The Mini couldn't turn the password off. Try again.";
		else web_auth_cookie(req, false);
	} else if (!pw[0]) {
		error = "Type a password.";
	} else if (strlen(pw) > WEB_AUTH_MAX) {
		error = "That password is too long. Use up to 64 characters.";
	} else if (web_auth_set(pw)) {
		web_auth_cookie(req, true);
	} else {
		error = "The Mini couldn't save the password. Try again.";
	}
	page_t b;
	page_alloc(&b);
	put(&b, "{\"password\":%s", web_auth_on() ? "true" : "false");
	if (error) {
		put(&b, ",\"error\":");
		put_json(&b, error);
	}
	put(&b, "}");
	httpd_resp_set_type(req, "application/json");
	httpd_resp_set_hdr(req, "Cache-Control", "no-store");
	esp_err_t err = httpd_resp_send(req, b.p, b.len);
	free(b.p);
	return err;
}

/* The sign-in page's password. Right: the browser gets its cookie and the page
 * it came for. */
static esp_err_t on_signin(httpd_req_t *req)
{
	char *body = read_body(req, 1024, NULL);
	char password[WEB_AUTH_MAX + 8] = "";
	if (body) form_get(body, "password", password, sizeof(password));
	free(body);
	if (!web_auth_on()) return redirect(req, "/");
	switch (web_auth_try(password)) {
	case WEB_AUTH_OK:
		web_auth_cookie(req, true);
		return redirect(req, "/");
	case WEB_AUTH_WAIT:
		return signin_page(req, "Too many wrong passwords. Wait a minute, then try again.");
	}
	return signin_page(req, "That isn't the password.");
}

static esp_err_t on_signout(httpd_req_t *req)
{
	free(read_body(req, 1024, NULL));
	web_auth_cookie(req, false);
	return redirect(req, "/");
}

/* System Stats, for web_screen.js: sizes in bytes as [free, all], the signal
 * in dBm, busy in percent over the last few seconds.
 * mac: the emulated Mac. cpu is the 680x0 (0 until it starts); mem is Mac OS's
 *   memory as Maclock Status reports it, or why it can't be shown.
 * esp: the ESP32's own share: core 0, which runs everything but the 68k, and
 *   the memory left to it once the Mac's RAM is set aside (the memory chip and
 *   the processor's own RAM together). */
static esp_err_t on_about(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	static const char *const why[] = {[MAC_MEM_STARTING] = "starting", [MAC_MEM_OLD] = "old", [MAC_MEM_NONE] = "none"};
	static char radio[24];
	if (!radio[0] || strcmp(radio, "unknown") == 0) net_radio_version(radio, sizeof(radio));
	int cpu;
	uint32_t ram;
	mac_about(&cpu, &ram);
	uint64_t mac_all = 0, mac_free = 0;
	int mac_mem = cpu ? mac_link_memory(&mac_all, &mac_free) : MAC_MEM_STARTING;
	uint64_t own_all = (uint64_t)esp_psram_get_size() - ram + heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
	uint64_t own_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) + heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
	page_t b;
	page_alloc(&b);
	put(&b, "{\"up\":%lld,\"mac\":{\"cpu\":%d,\"busy\":%d,\"mem\":", (long long)(esp_timer_get_time() / 1000000), cpu,
	    mac_busy_percent());
	if (mac_mem == MAC_MEM_OK) put(&b, "[%llu,%llu]}", (unsigned long long)mac_free, (unsigned long long)mac_all);
	else put(&b, "\"%s\"}", why[mac_mem]);
	put(&b, ",\"esp\":{\"busy\":%d,\"mem\":[%llu,%llu]},\"sd\":[%llu,%llu],\"version\":", board_busy_percent(),
	    (unsigned long long)own_free, (unsigned long long)own_all,
	    (unsigned long long)board_card_free_mb() << 20, (unsigned long long)board_card_size_mb() << 20);
	put_json(&b, update_version());
	put(&b, ",\"radio\":");
	put_json(&b, radio);
	char ssid[33];
	int rssi;
	if (net_signal(ssid, sizeof(ssid), &rssi)) {
		put(&b, ",\"wifi\":{\"ssid\":");
		put_json(&b, ssid);
		put(&b, ",\"rssi\":%d,\"ip\":", rssi);
		put_json(&b, net_ip() ? net_ip() : "");
		put(&b, "}");
	}
	put(&b, "}");
	httpd_resp_set_type(req, "application/json");
	httpd_resp_set_hdr(req, "Cache-Control", "no-store");
	esp_err_t err = httpd_resp_send(req, b.p, b.len);
	free(b.p);
	return err;
}

/* The pages' icon (favicon.png, embedded): a compact Mac */
extern const uint8_t favicon_png_start[] asm("_binary_favicon_png_start");
extern const uint8_t favicon_png_end[] asm("_binary_favicon_png_end");

static esp_err_t on_favicon(httpd_req_t *req)
{
	httpd_resp_set_type(req, "image/png");
	httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
	return httpd_resp_send(req, (const char *)favicon_png_start, favicon_png_end - favicon_png_start);
}

static esp_err_t on_play(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	char *body = read_body(req, 512, NULL);
	char chime[40] = "", why[120] = "";
	if (body) form_get(body, "chime", chime, sizeof(chime));
	free(body);
	if (chime[0] && settings_fetch_chime(chime, why, sizeof(why))) {
		char path[96];
		snprintf(path, sizeof(path), "%s/chimes/%s.wav", BOARD_CARD_DIR, chime);
		audio_play_chime(path);
	}
	httpd_resp_set_type(req, "text/plain");
	return httpd_resp_sendstr(req, why[0] ? why : "ok");
}

/* The Mini's name changed: answer to it now, and tell the router at the next lease */
void setup_web_name(const char *name)
{
	mdns_hostname_set(name);
	net_set_hostname(name);
	ESP_LOGI(TAG, "now %s.local", name);
}

/* Connections for browsers: each page's screen, and the connections browsers
 * keep open for what they load next. The server needs 3 more of lwIP's sockets
 * (one to listen on, two for its own messages); the rest are kept for the Mac's
 * network, downloads and updates. When browsers want more, the server closes
 * the connection used longest ago; a page's screen counts as used each time it
 * gets something, at least every 2 s (web_screen.c), so idle ones go first.
 * With lwIP's default 10 the server's 7 + 3 left none for anything else, so the
 * Mac's AppleTalk socket alone made the pages stop loading when a few were open. */
#define WEB_CONNECTIONS 16
#if CONFIG_LWIP_MAX_SOCKETS < WEB_CONNECTIONS + 16
#error "sdkconfig is older than sdkconfig.defaults: delete sdkconfig and build again"
#endif

void setup_web_start(void)
{
	static httpd_handle_t server;
	if (server) return;
	httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
	cfg.max_open_sockets = WEB_CONNECTIONS;
	cfg.stack_size = 16384;	/* handlers make HTTPS requests (ROM links, chimes) */
	cfg.uri_match_fn = httpd_uri_match_wildcard;
	cfg.max_uri_handlers = 24;
	cfg.lru_purge_enable = true;
	cfg.recv_wait_timeout = 30;
	cfg.send_wait_timeout = 30;	/* a browser asking where to save a disk copy stops reading for a while */
	cfg.core_id = 0;
	if (httpd_start(&server, &cfg) != ESP_OK) {
		ESP_LOGE(TAG, "web server failed");
		return;
	}
	web_screen_register(server);	/* before the catch-all below */
	disks_web_register(server);
	const httpd_uri_t uris[] = {
		{.uri = "/connect", .method = HTTP_POST, .handler = on_connect},
		{.uri = "/erase", .method = HTTP_POST, .handler = on_erase},
		{.uri = "/disk-choice", .method = HTTP_POST, .handler = on_disk_choice},
		{.uri = "/rom", .method = HTTP_POST, .handler = on_rom},
		{.uri = "/rom-url", .method = HTTP_POST, .handler = on_rom_url},
		{.uri = "/settings", .method = HTTP_POST, .handler = on_settings},
		{.uri = "/play", .method = HTTP_POST, .handler = on_play},
		{.uri = "/password", .method = HTTP_POST, .handler = on_password},
		{.uri = "/signin", .method = HTTP_POST, .handler = on_signin},
		{.uri = "/signout", .method = HTTP_POST, .handler = on_signout},
		{.uri = "/about.json", .method = HTTP_GET, .handler = on_about},
		{.uri = "/favicon.png", .method = HTTP_GET, .handler = on_favicon},
		{.uri = "/*", .method = HTTP_GET, .handler = on_get},
	};
	for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) httpd_register_uri_handler(server, &uris[i]);

	if (mdns_init() == ESP_OK) {
		settings_t s;
		settings_load(&s);
		mdns_hostname_set(s.hostname);
		mdns_instance_name_set("Macintosh Mini");
		mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
	}
	ESP_LOGI(TAG, "setup pages up");
}

/* ---------------------------------------------------------------- hotspot name server */

static volatile bool dns_run;
static int dns_sock = -1;

static void dns_task(void *arg)
{
	uint8_t buf[512];
	while (dns_run) {
		struct sockaddr_in from;
		socklen_t fl = sizeof(from);
		int n = recvfrom(dns_sock, buf, sizeof(buf) - 16, 0, (struct sockaddr *)&from, &fl);
		if (n < 12) continue;
		/* Find the end of the question: name, type, class */
		int p = 12;
		while (p < n && buf[p]) p += buf[p] + 1;
		p += 5;
		if (p > n || (buf[2] & 0x80)) continue;
		bool a = buf[p - 4] == 0 && buf[p - 3] == 1;	/* type A */
		buf[2] = 0x84 | (buf[2] & 1);	/* answer, authoritative, keep "recursion desired" */
		buf[3] = 0x80;
		buf[6] = 0, buf[7] = a ? 1 : 0;	/* answers */
		buf[8] = buf[9] = buf[10] = buf[11] = 0;
		n = p;
		if (a) {
			const uint8_t ans[] = {0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 4, 1};
			memcpy(buf + n, ans, sizeof(ans));
			n += sizeof(ans);
		}
		sendto(dns_sock, buf, n, 0, (struct sockaddr *)&from, fl);
	}
	close(dns_sock);
	dns_sock = -1;
	vTaskDelete(NULL);
}

void setup_dns_start(void)
{
	if (dns_run) return;
	dns_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY)};
	struct timeval tv = {.tv_sec = 1};
	setsockopt(dns_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	if (dns_sock < 0 || bind(dns_sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
		ESP_LOGE(TAG, "name server failed");
		if (dns_sock >= 0) close(dns_sock);
		dns_sock = -1;
		return;
	}
	dns_run = true;
	xTaskCreatePinnedToCore(dns_task, "dns", 3072, NULL, 4, NULL, 0);
}

void setup_dns_stop(void) { dns_run = false; }
