// SPDX-License-Identifier: BSD-2-Clause-Patent
// PCIe 0 and the radio behind it rest for a sleep of the tablet: link, chip, clocks and the vote for the way to the memory go. The registers of both ways, and the order of the way down. Every step
// leaves standing what the next one still needs; a register behind a clock or a domain that is gone would stop the machine.
// The two power domains stay on, as Linux has learned chip by chip (PWRSTS_RET_ON; gcc-sm8450, sm8550, sm8650, sc7280, eliza: switching them off "breaks the
// resume of PCIe controllers"): they go to retention by themselves when CX does. This chip's own table does not say so yet, and whether it is among them
// has not been tried here on its own. For that: DomainsToo, the vendor's and Linux' way for this chip (gcc-kaanapali.c: PWRSTS_OFF_ON), last of all.
// Order: Linux, pcie-designware-host.c (dw_pcie_suspend_noirq), pcie-qcom.c and phy-qcom-qmp-pcie.c; bits and domains: gcc-kaanapali.c.
#pragma once
#include <stdint.h>
#include "ClockVotes.h"

namespace baldur_link {

enum Area : unsigned {Votes, Gcc, Tcsr, Parf, Phy, Dbi, Atu, Ways, Manager};
enum Line : unsigned {ChipEnable, EndpointReset};               // WLAN_EN; PERST#, low = in reset

// Offsets in GCC + 0x52000: what the application processor votes for.
constexpr uint32_t kVotesA = 0x000, kMemoryClocks = 1u << 12 | 1u << 19, kVotesABits = kMemoryClocks | 1u << 22;     // aggre noc, ddrss qtb; phy rchng
constexpr uint32_t kVotesB = 0x008, kVotesBBits = 0x6f, kPipeVote = 1u << 4;            // slave, master, cfg, aux, slave q2a, cnoc sf
constexpr uint32_t kVotesC = 0x018, kVotesCBits = 1u << 31;                             // phy aux
constexpr uint32_t kDomainVotes = 0x14c, kDomainVoteBits = 1u << 0 | 1u << 2;           // set = collapse: PCIe 0, its PHY
// Offsets in GCC + 0x6b000.
constexpr uint32_t kCoreReset = 0x0000, kCoreDomain = 0x0004, kPhyDomain = 0x1000, kOwnSwitch = 1u << 0, kPipeSource = 0x090;          // own switch: set = collapse
constexpr uint32_t kMemorySide = 0x7c, kStands = 1u << 31;                               // GCC + 0x10000: gcc_ddrss_pcie_sf_qtb_clk, where PCIe's requests are translated
constexpr uint32_t kReferenceClock = 0x44;                                              // TCSR: PCIe 0 reference, bit 0
constexpr uint32_t kParfPhyCtrl = 0x040, kParfLtssm = 0x1b0, kParfPmState = 0x028;                   // the last: PM_STTS_1, where the vendor's driver looks for L2
constexpr uint32_t kPhyPowerDown = 0x1440, kPhySoftReset = 0x1400, kPhyStart = 0x1444;
constexpr uint32_t kElbiControl = 0xf24, kElbiTurnOff = 1u << 4;                        // pcie-qcom.c: ELBI_SYS_CTRL, PME_TURNOFF_MSG
constexpr uint32_t kManagerPower = 0x040, kManagerMask = 0x048;                       // the state manager + 0x1000: PWR_CTRL and its mask
constexpr uint32_t kStateL2 = 0x15, kStateL0 = 0x11, kStateDetectWait = 0x06;                            // pcie-designware.h: enum dw_pcie_ltssm

// Board: read(Area, at), write(Area, at, value), line(Line, high), memoryPath(on) (the vote for the way from PCIe to the memory), wait(microseconds).
// What stays for a test, to find what the way back needs: the way to the memory, the clocks towards it, the chip's own switch.
// Two more, to find why the link does not reach L2: the chip is not sent to D3hot first (the owner of its configuration space looks at it), and the link gets
// as long as the vendor's driver gives it (100 ms, pci-msm.c) instead of Linux' 10 ms.
enum Keep : uint32_t {KeepPath = 1, KeepMemoryClocks = 2, KeepChip = 4, DomainsToo = 8, ChipInD0 = 16, WaitLong = 32, AllKeeps = 63};

// Beside the links sits a small controller of its own (the vendor's PCIe state manager). It could put a link to rest by itself, if somebody gave it a program. Until then it counts as awake, and
// with that the chip as a whole never sleeps, though the main supply, the memory and everybody else do. Android overrides its two power registers before it knows a link (pci-msm.c, pcie_init;
// the addresses stand in its boot line, pcie_sm_regs), and so do we. Linux for this chip does not. Nothing of the link depends on it: 1 January 2027, 2815 of 2827 s asleep with the whole chip,
// and Wi-Fi as before. Its clock is one of those the boot program asks for. True: both hold.
template <class Board> bool managerAside(Board &board)
{
    board.write(Manager, kManagerPower, 1);
    board.write(Manager, kManagerMask, 1);
    return board.read(Manager, kManagerPower) == 1 && board.read(Manager, kManagerMask) == 1;
}

template <class Board> class LinkOff {
    Board &board_;
    void set(Area area, uint32_t at, uint32_t bits) { board_.write(area, at, board_.read(area, at) | bits); }
    void clear(Area area, uint32_t at, uint32_t bits) { board_.write(area, at, board_.read(area, at) & ~bits); }
    void unvote(uint32_t at, uint32_t bits)
    {
        const BaldurClockVotes turn;                            // the other drivers' votes are in the same words
        clear(Votes, at, bits);
    }

public:
    uint32_t before = 0, state = 0, port = 0, polls = 0;
    bool restedFirst = false, votesGone = false, domainsGone = false, memoryRests = false;
    explicit LinkOff(Board &board) : board_(board) {}

    // The endpoint is quiet: no bus master, no message on its way. up: its link stands.
    bool run(bool up, uint32_t keep = 0)
    {
        const uint32_t votesA = keep & KeepMemoryClocks ? kVotesABits & ~kMemoryClocks : kVotesABits;
        if (up) {                                               // both ends agree to L2; no answer is not a fault
            before = board_.read(Parf, kParfLtssm) & 0x3fu;
            board_.write(Dbi, kElbiControl, kElbiTurnOff);
            for (const uint32_t most = keep & WaitLong ? 100 : 10; polls < most; ++polls) {
                state = board_.read(Parf, kParfLtssm) & 0x3fu;
                if (state == kStateL2 || state <= kStateDetectWait) break;
                board_.wait(1000);
            }
            restedFirst = state == kStateL2;
            port = board_.read(Parf, kParfPmState);
            board_.write(Dbi, kElbiControl, 0);                 // an order that is still there goes out over the next link
        }
        clear(Parf, kParfLtssm, 1u << 8);
        board_.write(Atu, 0x204, 0);
        board_.write(Atu, 0x004, 0);
        board_.line(EndpointReset, false);
        board_.wait(1000);
        if (!(keep & KeepChip)) board_.line(ChipEnable, false);

        board_.write(Gcc, kPipeSource, (board_.read(Gcc, kPipeSource) & ~3u) | 2u);     // the crystal, before the PHY's own clock ends
        board_.write(Phy, kPhyStart, 0);
        set(Phy, kPhySoftReset, 1u);
        board_.write(Phy, kPhyPowerDown, 0);
        // The PHY's clocks first, as Linux does it (phy_power_off before the controller's). While its pipe and its aux clock both run, the core asks for the memory's side (ddrss qtb), and that
        // request stays when they stop: the side ran on through every sleep without anybody's vote, where it stands in Android. Only a reset of the core ends it, and only once those two clocks
        // are gone (each step tried by hand, awake, 1 January 2027). The way up begins with the same reset.
        unvote(kVotesB, kPipeVote);
        unvote(kVotesA, kVotesABits & ~kMemoryClocks);
        unvote(kVotesC, kVotesCBits);
        board_.write(Gcc, kCoreReset, 1);
        board_.wait(1000);
        board_.write(Gcc, kCoreReset, 0);
        board_.wait(1000);
        set(Parf, kParfPhyCtrl, 1u);

        // Then from the outside in: the ways to the processors and to the memory while the link's own clocks still run.
        unvote(kVotesA, votesA);
        unvote(kVotesB, kVotesBBits);
        votesGone = !(board_.read(Votes, kVotesB) & (kVotesBBits | kPipeVote)) && !(board_.read(Votes, kVotesA) & votesA) &&
                    !(board_.read(Votes, kVotesC) & kVotesCBits);
        board_.wait(10);
        memoryRests = board_.read(Ways, kMemorySide) & kStands;
        clear(Tcsr, kReferenceClock, 1u);
        if (votesGone && !(keep & KeepPath)) board_.memoryPath(false);      // somebody else's write brought a clock back: its way stays
        if (votesGone && keep & DomainsToo) {
            {
                const BaldurClockVotes turn;
                set(Votes, kDomainVotes, kDomainVoteBits);
            }
            board_.wait(500);
            domainsGone = !((board_.read(Gcc, kCoreDomain) | board_.read(Gcc, kPhyDomain)) >> 31);
        }
        return votesGone;
    }
};

}  // namespace baldur_link
