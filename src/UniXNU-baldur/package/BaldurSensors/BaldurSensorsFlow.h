// SPDX-License-Identifier: BSD-2-Clause-Patent
// The IPC router's flow control, our half of it. The DSP counts the packets it has sent to one of our ports, asks for a confirmation with the
// fifth and stops at the tenth, answers to requests included, until a RESUME_TX names that port: ours, the one that received, from that port
// to the sender (Linux net/qrtr; MiaM1ku's, lenzhang's and J3n5en's routers). BaldurQcom's QcomQrtr.c, the sheng copy, names the sender
// instead, which resumes nothing: on 2026-12-23 the stream ended after three samples and nothing was answered any more. So the request is
// taken out of a packet before that router sees it and answered here. No kernel: tests/logic_host.cpp.
#pragma once
#include <stdint.h>
#include "QcomQrtr.h"

namespace baldur_sensors {

class Flow {
    bool (*send_)(const uint8_t *packet, uint32_t length) = nullptr;
    uint32_t node_ = 0, toNode_ = 0, toPort_ = 0, port_ = 0;
    bool owed_ = false;

    static uint32_t word(const uint8_t *p) {return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;}
    static void put(uint8_t *p, uint32_t v) {for (unsigned i = 0; i < 4; ++i) p[i] = uint8_t(v >> 8 * i);}

public:
    static constexpr uint32_t kBytes = QCOM_QRTR_HEADER + 20;
    uint32_t asked = 0, sent = 0, refused = 0;

    void begin(uint32_t node, bool (*send)(const uint8_t *packet, uint32_t length))
    {
        node_ = node;
        send_ = send;
        owed_ = false;
    }
    bool owed() const {return owed_;}
    // One of these for each of our ports: two may be owed at the same time.
    static uint32_t toPort(const uint8_t *packet, uint32_t length) {return length < QCOM_QRTR_HEADER ? 0 : word(packet + 28);}

    // A received packet, before the router gets it. True when it asked for a confirmation: call answer() once it has been dealt with.
    bool take(uint8_t *packet, uint32_t length)
    {
        if (length < QCOM_QRTR_HEADER || word(packet) != 1 || word(packet + 4) != QCOM_QRTR_DATA || !word(packet + 16)) return false;
        put(packet + 16, 0);
        toNode_ = word(packet + 8);
        toPort_ = word(packet + 12);
        port_ = word(packet + 28);
        ++asked;
        owed_ = true;
        return true;
    }

    // Sends the confirmation that is due, if any. One the link refuses stays due: again with the next call.
    void answer()
    {
        if (!owed_ || !send_) return;
        uint8_t packet[kBytes] = {};
        const uint32_t header[] = {1, QCOM_QRTR_RESUME_TX, node_, port_, 0, kBytes - QCOM_QRTR_HEADER, toNode_, toPort_, QCOM_QRTR_RESUME_TX, node_, port_};
        for (unsigned i = 0; i < sizeof header / sizeof *header; ++i) put(packet + 4 * i, header[i]);
        if (!send_(packet, sizeof packet)) {
            ++refused;
            return;
        }
        ++sent;
        owed_ = false;
    }
};

}  // namespace baldur_sensors
