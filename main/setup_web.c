/*
 * setup_web.c - the setup pages a phone or computer opens, and the
 * hotspot's name server
 *
 * The pages look like the Pi build's (macintosh-mini, maclock-build/
 * mac_setup_web.py): one classic-Mac window on a dotted desktop. Which page
 * "/" shows follows what the Mini still needs: Wi-Fi (on the hotspot), the
 * card, the ROM, then settings. Once the Mac is running, "/" is the settings
 * page, on the home network at the Mini's address or macintosh-mini.local.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "setup.h"
#include "audio_esp32.h"
#include "board.h"
#include "disks.h"
#include "disks_web.h"
#include "downloads.h"
#include "net.h"
#include "settings.h"
#include "tz_zones.h"
#include "update.h"
#include "web_screen.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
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

static const char STYLE[] =
	":root{color-scheme:light}*{box-sizing:border-box}"
	"html{background:#a8a8a8;background-image:radial-gradient(#8c8c8c 1px,transparent 1px);background-size:4px 4px}"
	"body{margin:0;padding:16px;font:17px/1.4 \"Chicago\",\"ChicagoFLF\",-apple-system,system-ui,sans-serif;color:#000}"
	".win{max-width:460px;margin:0 auto;background:#fff;border:2px solid #000;box-shadow:3px 3px 0 #000}"
	".bar{position:relative;height:26px;border-bottom:2px solid #000;"
	"background:repeating-linear-gradient(#000 0 1px,#fff 1px 3px);background-clip:content-box;padding:4px 4px}"
	".bar h1{position:absolute;left:50%;top:1px;transform:translateX(-50%);margin:0;padding:0 10px;"
	"background:#fff;font-size:16px;line-height:22px;white-space:nowrap}"
	".body{padding:18px}p{margin:0 0 14px}label{display:block;margin:14px 0 6px;font-weight:600}"
	"input,select{width:100%;font:inherit;padding:10px;border:2px solid #000;border-radius:0;background:#fff;color:#000;min-height:46px}"
	"button{display:block;width:100%;margin-top:22px;font:inherit;font-weight:600;min-height:50px;background:#fff;color:#000;"
	"-webkit-appearance:none;appearance:none;border:2px solid #000;border-radius:12px;box-shadow:0 0 0 3px #fff,0 0 0 5px #000}"
	"button:active{background:#000;color:#fff}"
	".err{border:2px solid #000;padding:10px;margin-bottom:14px;background:#fff6c8}"
	".small{font-size:14px;color:#333}a{color:#000}.or{text-align:center;margin:18px 0 0}"
	".row{display:flex;gap:10px;align-items:end}.row>div{flex:1;min-width:0}"
	".row button{width:auto;margin:0;padding:0 14px;min-height:46px;border-radius:8px;box-shadow:none}"
	".check{display:flex;gap:10px;align-items:center;margin-top:18px;font-weight:600}"
	".check input{width:24px;min-height:24px;height:24px;margin:0;accent-color:#000}"
	"input[type=range]{padding:0;border:0;accent-color:#000}"
	".range{display:flex;gap:10px;align-items:center;font-size:14px}.range input{flex:1;min-width:0}"
	".choice{text-align:left;padding:12px 16px;font-weight:400}.choice b{display:block}"
	".choice span{font-size:14px;color:#333}.choice:active span{color:#fff}"
	".linkbtn{display:inline;width:auto;margin:0;padding:0;min-height:0;border:0;border-radius:0;box-shadow:none;"
	"background:none;font:inherit;text-decoration:underline;color:#000}.linkbtn:active{background:none;color:#000}"
	".prog{border:2px solid #000;height:22px;padding:2px;margin:6px 0 14px}"
	".up{margin-top:14px}.hint{font-size:13px;color:#555;margin:8px 0 0}"
	".addrow{display:flex;gap:8px;margin-top:10px}.addrow input{min-height:42px;padding:8px 10px;flex:1;min-width:0}"
	".addrow button{width:auto;margin:0;min-height:42px;padding:0 14px;border-radius:8px;box-shadow:none}"
	".prog i{display:block;height:100%;background:repeating-linear-gradient(90deg,#000 0 6px,#555 6px 8px)}";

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
	       "<meta name=\"color-scheme\" content=\"light\">%s<title>", head_extra ? head_extra : "");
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
	        "<input type=\"hidden\" name=\"tz\" id=\"tz\"><button type=\"submit\">Connect</button></form>"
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
	        "<form method=\"post\" action=\"/erase\"><button type=\"submit\">Erase the card</button></form>"
	        "<p class=\"or\"><a href=\"/other-card\">Use a different card</a></p>",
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
	        "<button id=\"up\" type=\"button\">Use this file</button><p class=\"or\">or</p>"
	        "<form method=\"post\" action=\"/rom-url\"><label for=\"u\">Paste its download link</label>"
	        "<input id=\"u\" name=\"url\" type=\"url\" inputmode=\"url\" autocapitalize=\"off\" autocorrect=\"off\" spellcheck=\"false\" placeholder=\"https://…\">"
	        "<button type=\"submit\">Download it</button></form>"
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
	        "<form method=\"post\" action=\"/disk-choice\">"
	        "<button class=\"choice\" name=\"choice\" value=\"ours\" type=\"submit\"><b>Use Mac OS 8.1</b>"
	        "<span>Recommended. Our disk, set up for the Mini. It downloads by itself while you add a ROM.</span></button>"
	        "<button class=\"choice\" name=\"choice\" value=\"own\" type=\"submit\"><b>Use my own disk</b>"
	        "<span>A Mac disk image from your phone or computer, or a download link.</span></button></form>"
	        "<p class=\"small\" style=\"margin-top:22px\">You can add more disks, or switch, later on the Mini's web page.</p>");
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
	        "<form method=\"post\" action=\"/disk-choice\"><p class=\"small\" style=\"margin-top:22px\">"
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
static void put_dim_menu(page_t *b, const char *id, const char *name, int value, int sun, const char *sun_name, int start,
                         bool sun_known)
{
	char t[12];
	put(b, "<select id=\"%s\" name=\"%s\"><option value=\"%s\"%s%s>%s</option><option disabled>&#8212;&#8212;</option>",
	    id, name, sun == DIM_SUNSET ? "sunset" : "sunrise", value == sun ? " selected" : "", sun_known ? "" : " disabled",
	    sun_name);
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

/* The settings form, in a window's body */
static void put_settings(page_t *b, bool starting, const char *note)
{
	settings_t s;
	settings_load(&s);
	if (note) put(b, "<p><b>%s</b></p>", note);
	put(b, "<form method=\"post\" action=\"/settings\"><label for=\"c\">Startup chime</label><div class=\"row\"><div>"
	        "<select id=\"c\" name=\"chime\">");
	for (int i = 0; settings_chimes[i].name; i++) {
		put(b, "<option value=\"%s\"%s>%s%s%s%s</option>", settings_chimes[i].file,
		    strcmp(s.chime, settings_chimes[i].file) == 0 ? " selected" : "", settings_chimes[i].name,
		    settings_chimes[i].year[0] ? " (" : "", settings_chimes[i].year, settings_chimes[i].year[0] ? ")" : "");
	}
	put(b, "<option value=\"\"%s>None</option></select></div><button id=\"play\" type=\"button\">&#9654; Play</button></div>",
	    s.chime[0] ? "" : " selected");

	put(b, "<label for=\"z\">Time zone</label><select id=\"z\" name=\"tz\">");
	for (size_t i = 0; i < sizeof(tz_zones) / sizeof(tz_zones[0]); i++) {
		put(b, "<option%s>%s</option>", strcmp(s.tz_name, tz_zones[i][0]) == 0 ? " selected" : "", tz_zones[i][0]);
	}
	put(b, "</select>");

	bool place = settings_tz_has_place(s.tz_name);
	put(b, "<label class=\"check\"><input id=\"d\" name=\"dim_on\" type=\"checkbox\" value=\"1\"%s>Dim at night</label>"
	        "<div class=\"row\"><div><label for=\"f1\">From</label>", s.dim_on ? " checked" : "");
	put_dim_menu(b, "f1", "dim_from", s.dim_from, DIM_SUNSET, "Sunset", 12 * 60, place);
	put(b, "</div><div><label for=\"f2\">Until</label>");
	put_dim_menu(b, "f2", "dim_until", s.dim_until, DIM_SUNRISE, "Sunrise", 0, place);
	put(b, "</div></div><label for=\"l\">How dim</label>"
	        "<div class=\"range\"><span>Off</span><input id=\"l\" name=\"dim_level\" type=\"range\" min=\"0\" max=\"100\" value=\"%d\"></div>",
	    s.dim_level);
	int sunset, sunrise;
	if ((s.dim_from == DIM_SUNSET || s.dim_until == DIM_SUNRISE) && settings_sun_times(s.tz_name, &sunset, &sunrise)) {
		char from[12], until[12];
		time_text(from, sizeof(from), s.dim_from == DIM_SUNSET ? sunset : s.dim_from);
		time_text(until, sizeof(until), s.dim_until == DIM_SUNRISE ? sunrise : s.dim_until);
		put(b, "<p class=\"small\" style=\"margin:12px 0 0\">Tonight %s to %s.</p>", from, until);
	}
	put(b, "<p class=\"small\" style=\"margin:12px 0 0\">Turn the dial to override the schedule.</p>"
	        "<button type=\"submit\">%s</button></form>"
	        "<p class=\"small\" style=\"margin:22px 0 0\">Software version %s. %s</p>"
	        "<script>"
	        /* Without a saved zone, start from the phone's own */
	        "%s"
	        "document.getElementById(\"play\").onclick=async function(){var c=document.getElementById(\"c\").value;"
	        "if(!c)return;this.disabled=true;this.textContent=\"Playing…\";"
	        "try{await fetch(\"/play\",{method:\"POST\",body:\"chime=\"+encodeURIComponent(c)})}catch(e){}"
	        "this.disabled=false;this.innerHTML=\"&#9654; Play\"}</script>",
	    starting ? "Start my Mac" : "Save", update_version(), update_status,
	    s.tz_name[0] ? "" : "try{var z=Intl.DateTimeFormat().resolvedOptions().timeZone,e=document.getElementById(\"z\");"
	                        "for(var i=0;i<e.options.length;i++)if(e.options[i].text===z)e.selectedIndex=i}catch(e){}");
}


static esp_err_t settings_page(httpd_req_t *req, bool starting, const char *note)
{
	page_t b;
	page_start(&b, "Settings", NULL);
	put_settings(&b, starting, note);
	return page_send(req, &b);
}

/* Once the Mac runs: its screen beside the settings (web_screen.c, .js, .css) */
extern const char web_screen_js[] asm("_binary_web_screen_js_start");
extern const char web_screen_css[] asm("_binary_web_screen_css_start");

static esp_err_t mac_page(httpd_req_t *req, const char *note)
{
	page_t b;
	page_alloc(&b);
	put(&b, "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
	        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
	        "<meta name=\"color-scheme\" content=\"light\"><title>Macintosh Mini</title><style>%s%s</style></head><body>"
	        "<div id=\"desk\"><div id=\"mac\"><div class=\"bezel\">"
	        "<div id=\"shot\"><canvas id=\"scr\" width=\"640\" height=\"480\" tabindex=\"0\" aria-label=\"The Mac's screen\"></canvas>"
	        "<div id=\"pill\"></div></div><div class=\"chin\"><span>Macintosh Mini</span><i></i></div></div>"
	        "<div class=\"tools\"><button id=\"restart\" type=\"button\">Restart</button>"
	        "<button id=\"cmd\" type=\"button\">&#8984; Command</button><button id=\"fs\" type=\"button\">Full screen</button>"
	        "<button id=\"kb\" type=\"button\">Keyboard</button></div></div>"
	        "<div id=\"right\"><div class=\"win\" id=\"set\"><div class=\"bar\"><h1>Settings</h1></div><div class=\"body\">",
	    STYLE, web_screen_css);
	put_settings(&b, false, note);
	put(&b, "</div></div><div class=\"win\" id=\"disks\"><div class=\"bar\"><h1>Disks</h1></div>"
	        "<div class=\"body\" id=\"dbody\"></div></div></div></div>"
	        "<input id=\"kbin\" autocapitalize=\"off\" autocorrect=\"off\" autocomplete=\"off\" spellcheck=\"false\" aria-hidden=\"true\">"
	        "<textarea id=\"clipin\" aria-hidden=\"true\" tabindex=\"-1\"></textarea>"
	        "<dialog id=\"ask\"><p>Restart your Mac? Anything not saved will be lost.</p>"
	        "<div class=\"acts\"><button id=\"no\" type=\"button\">Cancel</button><button id=\"yes\" type=\"button\">Restart</button></div></dialog>"
	        "<script>%s</script><script>%s\nMiniDisks.window(document.getElementById(\"dbody\"));</script></body></html>",
	    web_screen_js, web_disks_js);
	return send_page(req, &b);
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
	put(&b, "<p>To change these settings later, open this page on your home Wi-Fi:</p><p><b>macintosh-mini.local</b>");
	if (net_ip()) put(&b, "<br><span class=\"small\">or http://%s</span>", net_ip());
	put(&b, "</p><p class=\"small\">To join a different Wi-Fi network, hold the Mini's left button for 10 seconds.</p>");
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
	if (setup_state.active && setup_state.settings_needed && !setup_state.settings_done) return settings_page(req, true, NULL);
	if (setup_state.active) return all_set_page(req);
	if (web_screen_ready()) return mac_page(req, NULL);
	return settings_page(req, false, NULL);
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

static esp_err_t on_get(httpd_req_t *req)
{
	/* On the hotspot, every address leads to the setup page: that's what makes phones open it */
	if (from_hotspot(req)) return redirect(req, "http://" HOTSPOT_IP "/");
	if (strcmp(req->uri, "/other-card") == 0) {
		setup_state.erase_declined = true;
		return other_card_page(req);
	}
	if (strcmp(req->uri, "/") != 0 && strncmp(req->uri, "/?", 2) != 0) return redirect(req, "/");
	return home(req);
}

static esp_err_t on_connect(httpd_req_t *req)
{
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
	char *body = read_body(req, 4096, NULL);
	if (!body) return redirect(req, "/");
	settings_t s;
	settings_load(&s);
	char v[64];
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
	if (setup_state.active) {
		setup_state.settings_done = true;
		return all_set_page(req);
	}
	if (web_screen_ready()) return mac_page(req, "Saved.");
	return settings_page(req, false, "Saved.");
}

static esp_err_t on_play(httpd_req_t *req)
{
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
		{.uri = "/*", .method = HTTP_GET, .handler = on_get},
	};
	for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) httpd_register_uri_handler(server, &uris[i]);

	if (mdns_init() == ESP_OK) {
		mdns_hostname_set("macintosh-mini");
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
