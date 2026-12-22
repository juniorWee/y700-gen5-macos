// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The two connectors and the controller's root ports. One controller serves both connectors; its USB 2 data lines go through a switch to one
// of them at a time, its USB 3 lines only to the bottom one.
#include <stdint.h>
#include "BaldurUsbBoard.h"
#include "BaldurUsbIo.h"

namespace {

enum : unsigned {Bottom = 0, Side = 1, Automatic = 2};
inline const char *connectorName(unsigned c) {return c == Bottom ? "bottom" : c == Side ? "side" : "automatic";}

// Which connector the USB 2 lines go to. A fixed choice never touches the other connector's lines, so a charger there cannot notice.
class Connector {
    static constexpr uint64_t kLook = 2000, kAfterDevice = 3000, kPatience = 15000, kAvoid = 600000;    // ms
    unsigned mode_ = Side, now_ = Side;
    uint64_t decide_ = 0, strange_ = 0, avoid_[2] = {};

public:
    unsigned now() const {return now_;}
    bool automatic() const {return mode_ == Automatic;}

    void begin(unsigned mode, uint64_t ms)
    {
        mode_ = mode > Automatic ? unsigned(Side) : mode;
        now_ = mode_ == Bottom ? unsigned(Bottom) : unsigned(Side);
        decide_ = ms + kLook;
        strange_ = avoid_[0] = avoid_[1] = 0;
    }

    // usb2, usb3: something is connected to such a root port; answered: macOS has a device on the bus.
    unsigned next(uint64_t ms, bool usb2, bool usb3, bool answered)
    {
        if (mode_ != Automatic) return now_;
        if (usb3 || (usb2 && answered)) {
            strange_ = 0;
            decide_ = ms + kAfterDevice;
            if (usb3) now_ = Bottom;
            return now_;
        }
        if (usb2) {                                     // a device that does not answer yet, or a charger that holds a data line up
            if (!strange_) strange_ = ms;
            if (ms - strange_ < kPatience) return now_;
            avoid_[now_] = ms + kAvoid;                 // its handshake with the charger chip must not be disturbed again and again
            strange_ = 0;
            decide_ = ms;
        }
        strange_ = 0;
        if (ms < decide_) return now_;
        decide_ = ms + kLook;
        if (ms >= avoid_[now_ ^ 1u]) now_ ^= 1u;
        return now_;
    }
};

class SwitchPin {
    Window pin_ = {};
    uint32_t foundConfig_ = 0, foundLevel_ = 0;
    bool taken_ = false;

public:
    bool open() {return pin_.open(kSwitchPinPa, 0x1000);}
    unsigned level() const {return pin_.get(4) & 1u;}
    uint32_t config() const {return pin_.get(0);}
    void select(unsigned connector)
    {
        if (!taken_) {
            foundConfig_ = pin_.get(0);
            foundLevel_ = pin_.get(4);
            taken_ = true;
        }
        pin_.change(4, 2u, connector == Side ? 2u : 0u);            // the level first, then the pin as an output
        pin_.change(0, 0xfu << 2 | 3u, 1u | 1u << 9);               // GPIO function, pull-down, output enable
    }
    void giveBack()
    {
        if (!taken_) return;
        pin_.put(4, foundLevel_ & 2u);
        pin_.put(0, foundConfig_);
        taken_ = false;
    }
};

struct RootPorts {
    static constexpr unsigned kMost = 8;
    uint32_t operational = 0, runtime = 0;
    unsigned count = 0;
    uint32_t usb3 = 0;                                              // bit per port

    bool find(const Window &xhci)
    {
        const uint32_t capability = xhci.get(0), structure = xhci.get(4), extended = (xhci.get(0x10) >> 16) * 4;
        operational = capability & 0xff;
        runtime = xhci.get(0x18) & ~0x1fu;
        count = structure >> 24;
        usb3 = 0;
        if (operational < 0x20 || !count || count > kMost || operational + 0x400 + 0x10 * count > kXhciBytes || runtime + 0x80 > kXhciBytes) {
            return false;
        }
        uint32_t at = extended;
        for (unsigned i = 0; i < 32 && at && at + 12 <= kXhciBytes; ++i) {
            const uint32_t head = xhci.get(at);
            if ((head & 0xff) == 2) {                               // supported protocol: which ports speak it
                const uint32_t range = xhci.get(at + 8), first = range & 0xff, ports = (range >> 8) & 0xff;
                for (uint32_t p = first; (head >> 24) == 3 && p && p < first + ports && p <= count; ++p) usb3 |= 1u << (p - 1);
            }
            const uint32_t next = ((head >> 8) & 0xff) * 4;
            at = next ? at + next : 0;
        }
        return true;
    }
    uint32_t status(const Window &xhci, unsigned port) const {return xhci.get(operational + 0x400 + 0x10 * port);}     // port from 0
    bool isUsb3(unsigned port) const {return (usb3 >> port) & 1u;}
};

inline bool connected(uint32_t portsc) {return portsc & 1u;}
// The parts of a port's status worth a line when they change: connected, enabled, over-current, resetting, link state, power, speed.
constexpr uint32_t kPortNews = 0x3ffb;
inline const char *speedName(uint32_t portsc)
{
    static const char *const names[] = {"no speed", "full speed", "low speed", "high speed", "5 Gbit/s", "10 Gbit/s"};
    const uint32_t speed = (portsc >> 10) & 0xf;
    return speed < 6 ? names[speed] : "unknown speed";
}

}  // namespace
