/*
 * ether_esp32.cpp - the Mac's network: AppleTalk over Wi-Fi
 *
 * Basilisk II's own UDP tunnel (ether.cpp, the "udptunnel" setting) carries
 * the Mac's Ethernet packets in UDP broadcasts on port 6066, the same way the
 * Pi build does, so AppleTalk printers (an AirWriter) and other Macs on the
 * network see this one. This file is the platform half: a task that watches
 * the tunnel's socket and wakes the Mac when packets arrive. There's no
 * Ethernet device behind it, so packets that aren't AppleTalk go nowhere.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"

#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/select.h>

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "prefs.h"
#include "ether.h"
#include "ether_defs.h"

#include "esp_log.h"
#include "net.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "appletalk";

static int fd = -1;
static volatile bool udp_active;

/* ether.cpp finds this machine's address by looking up its host name; the
 * name here is the Wi-Fi address itself, which the lookup turns straight back
 * into an address. The Mac's Ethernet address is made from it. */
extern "C" int gethostname(char *name, size_t len)
{
	const char *ip = net_ip();
	if (!ip || !len) return -1;
	strlcpy(name, ip, len);
	return 0;
}

bool ether_init(void) { return false; }	/* no Ethernet device: everything goes through the tunnel */
void ether_exit(void) {}
void ether_reset(void) {}
int16 ether_add_multicast(uint32 pb) { return noErr; }
int16 ether_del_multicast(uint32 pb) { return noErr; }
int16 ether_attach_ph(uint16 type, uint32 handler) { return noErr; }
int16 ether_detach_ph(uint16 type) { return noErr; }

int16 ether_write(uint32 wds)
{
	uint32 hdr = ReadMacInt32(wds + 2);
	memcpy(Mac2HostAddr(hdr + 6), ether_addr, 6);
	return noErr;
}

/* Wake the Mac when a packet is waiting; it reads them all in EtherInterrupt() */
static void watch_task(void *arg)
{
	while (udp_active) {
		fd_set rd;
		FD_ZERO(&rd);
		FD_SET(fd, &rd);
		struct timeval tv = {0, 200000};
		if (select(fd + 1, &rd, NULL, NULL, &tv) > 0) {
			SetInterruptFlag(INTFLAG_ETHER);
			TriggerInterrupt();
			/* until the Mac has taken them */
			for (int i = 0; i < 200 && (InterruptFlags & INTFLAG_ETHER); i++) vTaskDelay(1);
		}
	}
	vTaskDelete(NULL);
}

bool ether_start_udp_thread(int socket_fd)
{
	fd = socket_fd;
	udp_active = true;
	xTaskCreatePinnedToCore(watch_task, "appletalk", 3072, NULL, 4, NULL, 0);
	ESP_LOGI(TAG, "AppleTalk over Wi-Fi (UDP port %d), address %02x:%02x:%02x:%02x:%02x:%02x", (int)PrefsFindInt32("udpport"),
	         ether_addr[0], ether_addr[1], ether_addr[2], ether_addr[3], ether_addr[4], ether_addr[5]);
	return true;
}

void ether_stop_udp_thread(void) { udp_active = false; }

void EtherInterrupt(void)
{
	if (!udp_active) return;
	EthernetPacket ether_packet;
	uint32 packet = ether_packet.addr();
	for (;;) {
		struct sockaddr_in from;
		socklen_t from_len = sizeof(from);
		ssize_t length = recvfrom(fd, Mac2HostAddr(packet), 1514, MSG_DONTWAIT, (struct sockaddr *)&from, &from_len);
		if (length < 14) break;
		ether_udp_read(packet, length, &from);
	}
}
