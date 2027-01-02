// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the files of the Wi-Fi driver share.
//   BaldurWifi.cpp       start, worker thread, what the ath12k core asks the board for, the supplicant's control socket
//   BaldurWifiPcie.cpp   pins, clocks, PHY, link, registers and interrupts of PCIe 0 and of the WCN7860 behind it
//   BaldurWifiDma.cpp    memory the radio may reach, and its entry in the apps SMMU
//   BaldurWifiNet.cpp    frames between the radio and en0; the requests of airportd (Apple80211)
//   BaldurWifiEther.cpp  en0 itself (IOEthernetController)
//   BaldurWifiAwdl.cpp, BaldurWifiAwdlEther.cpp  AirDrop's awdl0, only with baldur-awdl=1
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/kernel_types.h>
#include "../BaldurQcom/PlainIo.h"

#define WLOG(format, ...) IOLog("BALDUR Wifi: " format "\n", ##__VA_ARGS__)

extern "C" {
// A line of the core or of the network side: rate limited, hardware addresses removed (BaldurWifi.cpp).
void baldur_wifi_logf(int level, const char *format, ...) __attribute__((format(printf, 2, 3)));
// The worker looks for work now: a frame, a request or an interrupt is waiting.
void baldur_wifi_wake(void);
// The core has stopped for good inside one of its calls: nobody may enter it any more.
bool baldur_wifi_dead(void);
// This tablet's made-up address (local, unicast), the same at every start; also the one of en0 without Wi-Fi (BaldurEthernet.cpp).
void baldur_wifi_mac(uint8_t mac[6]);

// Network side (BaldurWifiNet.cpp). attach: en0 exists. ready/failed: the radio works or does not. leave: the driver gives the network up
// and tells macOS (worker thread). opened: the framework has a request channel. sent: frames handed to the radio.
void baldur_wifi_net_attach(void);
void baldur_wifi_net_ready(const uint8_t mac[6]);
void baldur_wifi_net_failed(void);
void baldur_wifi_net_leave(void);
void baldur_wifi_net_sleep(void);                               // worker thread: the radio goes for a sleep; baldur_wifi_net_ready when it is back
void baldur_wifi_net_opened(void);
uint32_t baldur_wifi_net_sent(void);
bool baldur_wifi_net_usable(void);                              // the core may be entered
bool baldur_wifi_net_power(void);                               // macOS wants the radio on
void baldur_wifi_net_country(char code[3]);

// en0 (BaldurWifiEther.cpp). start: true when this driver publishes en0, so that nobody else has to.
bool baldur_wifi_ethernet_start(void);
void baldur_wifi_ethernet_attach(int (*output)(mbuf_t), int (*request)(unsigned long, void *),
                                 int (*kernelRequest)(unsigned long, void *, void *, uint32_t));
void baldur_wifi_ethernet_link(bool up);
void baldur_wifi_ethernet_speed(uint64_t bitsPerSecond);
ifnet_t baldur_wifi_ethernet_ifnet(void);

// AirDrop (BaldurWifiAwdl.cpp). start: after en0; does nothing without baldur-awdl=1, and then neither does any of the others.
void baldur_wifi_awdl_start(void);
bool baldur_wifi_awdl(void);                                    // awdl0 exists
void baldur_wifi_awdl_radio(void);                              // the radio came up, or macOS switched it
void baldur_wifi_awdl_sleep(void);                              // the radio goes for a sleep; baldur_wifi_awdl_radio when it is back
void baldur_wifi_awdl_failed(void);                             // any thread, as baldur_wifi_net_failed
// from awdl0 (BaldurWifiAwdlEther.cpp)
void baldur_wifi_awdl_opened(void);
void baldur_wifi_awdl_enabled(bool on);
int baldur_wifi_awdl_output(mbuf_t packet);                     // takes the packet in any case; an errno
int baldur_wifi_awdl_ioctl(unsigned long command, void *request);
int baldur_wifi_awdl_request(unsigned long command, void *request, void *data, uint32_t capacity);
// to awdl0. publish: null, or the step that failed.
const char *baldur_wifi_awdl_publish(const uint8_t mac[6]);
void baldur_wifi_awdl_link(bool up);
ifnet_t baldur_wifi_awdl_ifnet(void);
void baldur_wifi_awdl_event(uint32_t code, const void *payload, size_t length);
}

namespace baldur_wifi {

struct Region {
    IOMemoryMap *map;
    uintptr_t va;
};
bool mapRegion(uint64_t physical, uint64_t bytes, Region &region, IOOptionBits cache = kIOMapInhibitCache);
inline uint32_t rd32(uintptr_t base, uint32_t at) { return baldur_io::load32(base + at); }
inline void wr32(uintptr_t base, uint32_t at, uint32_t value) { baldur_io::store32(base + at, value); }

// One line before anything that can stop the machine, written to storage at once: the last such line names the step.
void step(const char *what);

// ---- PCIe 0 and the endpoint ----
struct Endpoint {
    uintptr_t bar;
    uint32_t barBytes, id, msiCapability;
};
bool pcieMap();                              // registers that are always reachable (GCC, TLMM, TCSR); nothing else is touched
void pcieLook();                             // level 1: their values
void pcieAside();                            // the controller beside the link no longer keeps the chip awake (LinkOff.h); once
bool pciePowerUp();                          // rails, chip enable, power domains, clocks
bool pcieLinkUp(Endpoint &endpoint);         // PHY, link, identification, BAR 0
void pcieBusMaster();                        // the endpoint may reach memory from now on
uint32_t pcieRest(uint32_t level);           // may the link sleep between packets (LinkRest.h): 0 never, 1 L1, 2 L1.2 as well. What is in force now
bool pcieAlive();                            // the link is up; false for good once it was lost
bool pcieRestoreAfterReset();                // the chip's own reset may have cleared BAR 0 and the command register: put back
void pcieLinkText(char *text, size_t size);
void pcieStop(const char *why);              // bus master off, SMMU entry gone, link down, chip off
bool pcieSleep(uint32_t keep);               // for a sleep of the tablet: link, chip, clocks and way to the memory; keep: baldur_link::Keep, for tests. Once the firmware is stopped (LinkOff.h)
bool pcieWake();                             // and all of it back
int pcieConfigRead(int offset, int size, uint32_t *value);
int pcieConfigWrite(int offset, int size, uint32_t value);

int msiAttach(uint64_t target);              // the root complex's own MSI receiver on SPI 141
uint32_t msiTake();                          // the vectors since the last call; also reads the receiver itself while no interrupt has come
bool msiTrusted();                           // an interrupt has delivered a vector: no polling needed
void msiCheck(uint64_t nowMs);               // one line about the delivery; back to polling when it stops
extern volatile uint32_t gMsiInterrupts, gMsiVectors;

// ---- memory for the radio ----
constexpr uint64_t kDmaBase = 0xb0000000ull;     // low DDR that XNU does not own and the device tree does not reserve
constexpr uint32_t kDmaBytes = 128u << 20;
bool dmaInit();
void *dmaAlloc(size_t bytes, uint64_t *bus);
void dmaFree(size_t bytes, void *memory, uint64_t bus);
uint64_t dmaBus(void *memory, size_t bytes, int direction);
void dmaSync(uint64_t bus, size_t bytes, int direction);
void dmaText(char *text, size_t size);
bool smmuLook();
bool smmuMap();
void smmuUnmap();
void smmuFaults(char *text, size_t size);

}  // namespace baldur_wifi
