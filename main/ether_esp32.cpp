/*
 * ether_esp32.cpp - the Mac's network: AppleTalk and the internet over Wi-Fi
 *
 * Like the Pi build, the Mac gets two paths:
 * - AppleTalk goes through Basilisk II's own UDP tunnel (ether.cpp, the
 *   "udptunnel" setting): UDP broadcasts on port 6066, where AppleTalk
 *   printers (an AirWriter) and other Macs on the network hear it.
 * - Everything else (TCP/IP) goes to slirp, Basilisk II's built-in NAT
 *   (third_party/.../src/slirp), which hands the Mac an address by DHCP and
 *   makes its connections with the board's own sockets.
 * This file is the platform half: it feeds packets between the Mac, slirp
 * and the tunnel, and wakes the Mac when packets arrive for it.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"

#include <errno.h>
#include <fcntl.h>
#include <map>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <netinet/in.h>

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "prefs.h"
#include "ether.h"
#include "ether_defs.h"
#include "libslirp.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_vfs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "net.h"
#include "mac_link.h"
#include "serial_esp32.h"

static const char *TAG = "macnet";

static int udp_fd = -1;
static volatile bool udp_active;
static bool slirp_ok;
static std::map<uint16, uint32> net_protocols;	/* packet type -> Mac protocol handler */

/* Packets between the Mac and slirp, in PSRAM */
typedef struct {
	uint16_t len;
	uint8_t data[1514];
} packet_t;
static QueueHandle_t to_slirp, to_mac;
static volatile uint32_t n_out, n_in, n_dropped;	/* packets Mac -> slirp, slirp -> Mac, lost */

/* ---------------------------------------------------------------- what ether.cpp and slirp ask the system */

/* ether.cpp and slirp find this machine's address by looking up its host
 * name; the name here is the Wi-Fi address itself, which the lookup turns
 * straight back into an address. */
extern "C" int gethostname(char *name, size_t len)
{
	const char *ip = net_ip();
	if (!ip || !len) return -1;
	strlcpy(name, ip, len);
	return 0;
}

/* slirp reads the name server from /etc/resolv.conf: serve that one file,
 * made from the Wi-Fi's own name server. */
static char resolv[64];
static int resolv_pos;

static int resolv_open(const char *path, int flags, int mode)
{
	if (strcmp(path, "/resolv.conf") != 0) {
		errno = ENOENT;
		return -1;
	}
	esp_netif_dns_info_t dns = {};
	esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
	if (!sta || esp_netif_get_dns_info(sta, ESP_NETIF_DNS_MAIN, &dns) != ESP_OK || !dns.ip.u_addr.ip4.addr) {
		errno = ENOENT;
		return -1;
	}
	snprintf(resolv, sizeof(resolv), "nameserver " IPSTR "\n", IP2STR(&dns.ip.u_addr.ip4));
	resolv_pos = 0;
	return 0;
}

static ssize_t resolv_read(int fd, void *dst, size_t size)
{
	size_t left = strlen(resolv) - resolv_pos;
	if (size > left) size = left;
	memcpy(dst, resolv + resolv_pos, size);
	resolv_pos += size;
	return size;
}

static int resolv_close(int fd) { return 0; }

static void register_resolv_conf(void)
{
	static bool done;
	if (done) return;
	esp_vfs_t vfs = {};
	vfs.flags = ESP_VFS_FLAG_DEFAULT;
	vfs.open = resolv_open;
	vfs.read = resolv_read;
	vfs.close = resolv_close;
	done = esp_vfs_register("/etc", &vfs, NULL) == ESP_OK;
}

/* ---------------------------------------------------------------- slirp */

extern "C" int slirp_can_output(void) { return 1; }

/* slirp has a packet for the Mac */
extern "C" void slirp_output(const uint8 *packet, int len)
{
	if (len < 14 || len > 1514) return;
	packet_t *p = (packet_t *)heap_caps_malloc(sizeof(packet_t), MALLOC_CAP_SPIRAM);
	if (!p) return;
	p->len = len;
	memcpy(p->data, packet, len);
	if (xQueueSend(to_mac, &p, 0) != pdTRUE) {
		free(p);	/* the Mac is behind; TCP will send it again */
		n_dropped++;
		return;
	}
	n_in++;
	SetInterruptFlag(INTFLAG_ETHER);
	TriggerInterrupt();
}

static void slirp_task(void *arg)
{
	int64_t last_report = 0;
	uint32_t last_out = 0, last_in = 0;
	for (;;) {
		int64_t now = esp_timer_get_time();
		if (now - last_report > 60000000 && (n_out != last_out || n_in != last_in)) {
			ESP_LOGI(TAG, "internet: %lu packets from the Mac, %lu to it, %lu dropped", (unsigned long)n_out,
			         (unsigned long)n_in, (unsigned long)n_dropped);
			last_report = now, last_out = n_out, last_in = n_in;
		}
		/* Packets from the Mac */
		packet_t *p;
		while (xQueueReceive(to_slirp, &p, 0) == pdTRUE) {
			n_out++;
			slirp_input(p->data, p->len);
			free(p);
		}
		/* Slirp's own sockets, and its timers */
		fd_set rfds, wfds, xfds;
		int nfds = -1;
		FD_ZERO(&rfds);
		FD_ZERO(&wfds);
		FD_ZERO(&xfds);
		slirp_select_fill(&nfds, &rfds, &wfds, &xfds);
		/* short: the Mac's packets come by queue, not by socket */
		struct timeval tv = {0, 5000};
		if (nfds < 0) {
			vTaskDelay(pdMS_TO_TICKS(5));
			slirp_select_poll(&rfds, &wfds, &xfds);
		} else if (select(nfds + 1, &rfds, &wfds, &xfds, &tv) >= 0) {
			slirp_select_poll(&rfds, &wfds, &xfds);
		}
	}
}

/* ---------------------------------------------------------------- the driver */

/* The "Ethernet device" behind the tunnel is slirp: ether.cpp sends
 * AppleTalk through the tunnel and everything else to ether_write(). */
bool ether_init(void)
{
	register_resolv_conf();
	if (slirp_init() < 0) {
		ESP_LOGW(TAG, "no internet for the Mac: no name server known yet");
		return false;
	}
	to_slirp = xQueueCreate(32, sizeof(packet_t *));
	to_mac = xQueueCreate(64, sizeof(packet_t *));
	xTaskCreatePinnedToCore(slirp_task, "slirp", 8192, NULL, 4, NULL, 0);
	slirp_ok = true;
	ESP_LOGI(TAG, "internet for the Mac through slirp (the Mac should use DHCP)");
	return true;
}

void ether_exit(void) {}
/* Called on every Mac restart (EMUL_OP_RESET), the one platform call there is:
 * the serial ports need resetting then too, and after a restart the Mini asked
 * Mac OS for, the Mini restarts instead (this doesn't return then) */
void ether_reset(void)
{
	net_protocols.clear();
	SerialReset();
	mac_link_mac_reset();
}
int16 ether_add_multicast(uint32 pb) { return noErr; }
int16 ether_del_multicast(uint32 pb) { return noErr; }

int16 ether_attach_ph(uint16 type, uint32 handler)
{
	if (net_protocols.find(type) != net_protocols.end()) return lapProtErr;
	net_protocols[type] = handler;
	return noErr;
}

int16 ether_detach_ph(uint16 type)
{
	return net_protocols.erase(type) ? noErr : lapProtErr;
}

/* A packet from the Mac that isn't AppleTalk: to slirp */
int16 ether_write(uint32 wds)
{
	if (!slirp_ok) return noErr;
	packet_t *p = (packet_t *)heap_caps_malloc(sizeof(packet_t), MALLOC_CAP_SPIRAM);
	if (!p) return excessCollsns;
	p->len = ether_wds_to_buffer(wds, p->data);
	if (xQueueSend(to_slirp, &p, 0) != pdTRUE) {
		free(p);
		return excessCollsns;
	}
	return noErr;
}

/* Hand a received packet to the Mac protocol handler for its type */
static void dispatch(uint32 p, uint32 length)
{
	uint16 type = ReadMacInt16(p + 12);
	auto it = net_protocols.find(type <= 1500 ? 0 : type);
	if (it == net_protocols.end() || it->second == 0) return;
	Mac2Mac_memcpy(ether_data + ed_RHA, p, 14);
	M68kRegisters r;
	r.d[0] = type;
	r.d[1] = length - 14;
	r.a[0] = p + 14;
	r.a[3] = ether_data + ed_RHA + 14;
	r.a[4] = ether_data + ed_ReadPacket;
	Execute68k(it->second, &r);
}

/* ---------------------------------------------------------------- the AppleTalk tunnel */

/* Wake the Mac when a tunnel packet is waiting; it reads them all in EtherInterrupt() */
static void watch_task(void *arg)
{
	while (udp_active) {
		fd_set rd;
		FD_ZERO(&rd);
		FD_SET(udp_fd, &rd);
		struct timeval tv = {0, 200000};
		if (select(udp_fd + 1, &rd, NULL, NULL, &tv) > 0) {
			SetInterruptFlag(INTFLAG_ETHER);
			TriggerInterrupt();
			for (int i = 0; i < 200 && (InterruptFlags & INTFLAG_ETHER); i++) vTaskDelay(1);	/* until taken */
		}
	}
	vTaskDelete(NULL);
}

bool ether_start_udp_thread(int socket_fd)
{
	udp_fd = socket_fd;
	udp_active = true;
	xTaskCreatePinnedToCore(watch_task, "appletalk", 3072, NULL, 4, NULL, 0);
	ESP_LOGI(TAG, "AppleTalk over Wi-Fi (UDP port %d), address %02x:%02x:%02x:%02x:%02x:%02x", (int)PrefsFindInt32("udpport"),
	         ether_addr[0], ether_addr[1], ether_addr[2], ether_addr[3], ether_addr[4], ether_addr[5]);
	return true;
}

void ether_stop_udp_thread(void) { udp_active = false; }

void EtherInterrupt(void)
{
	EthernetPacket ether_packet;
	uint32 packet = ether_packet.addr();
	/* AppleTalk from the tunnel */
	while (udp_active) {
		struct sockaddr_in from;
		socklen_t from_len = sizeof(from);
		ssize_t length = recvfrom(udp_fd, Mac2HostAddr(packet), 1514, MSG_DONTWAIT, (struct sockaddr *)&from, &from_len);
		if (length < 14) break;
		ether_udp_read(packet, length, &from);
	}
	/* The internet, from slirp */
	packet_t *p;
	while (slirp_ok && xQueueReceive(to_mac, &p, 0) == pdTRUE) {
		memcpy(Mac2HostAddr(packet), p->data, p->len);
		uint32 len = p->len;
		free(p);
		dispatch(packet, len);
	}
}
