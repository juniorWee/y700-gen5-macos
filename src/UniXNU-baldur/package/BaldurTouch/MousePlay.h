// SPDX-License-Identifier: BSD-2-Clause-Patent
// A mouse the kernel pretends (BaldurMouse.cpp): what it plays, report by report, at an even rate, and the record of every report it handed over.
// For a drag nobody makes, measured by package/BaldurDesktop/mouse/baldur-mousedrag.m. No kernel calls in here: tests/mouse_play.cpp runs it on a Mac.
//
// Commands, one per write to /dev/baldurmouse (text):
//   rate R                 reports a second, 50 to 1000 (125 as a USB mouse's, 1000 as a gaming mouse's); the next play uses it
//   move DX DY N           the pointer moved by DX,DY counts, spread evenly over N reports (1 to 2000), the button as it is
//   drag STEP16 AMPLITUDE MS   one report pressing the left button, then reports moving left and right evenly: STEP16 sixteenths of a count a report,
//                          turning when AMPLITUDE counts from the start are reached, for MS milliseconds (30000 at most); then one report releasing
//   drag STEP16 AMPLITUDE MS 1   the same with the reports as far apart as a real wireless mouse's were (kWirelessGaps) and no longer evenly; the rate is not used
//   stop                   whatever plays ends with the next report, which releases the button if it is down
// A play begins with the first report due at once and the rest due every 1/R s after it, counted from the first, so that nothing drifts. Reading gives one
// line a report since the last read, "SEQ NS LATE DX DY BUTTONS KIND": the report's number, when it was handed over (nanoseconds of the uptime clock,
// CLOCK_UPTIME_RAW), how many nanoseconds after it was due, what it said, and what it was for (0 move, 1 press, 2 sway, 3 release, 4 stop). "lost N"
// stands for lines nobody read in time (the ring holds 16384). Every play ends with the button up, also when the program that asked for it is gone.
#pragma once
#include <stdint.h>
#include <string.h>

namespace baldur_mouse {

enum : uint32_t {kReportBytes = 5, kRing = 16384, kRateLeast = 50, kRateMost = 1000, kMoveMost = 2000, kDragMostMs = 30000, kAmplitudeMost = 4000, kStepMost = 16 * 64};
enum Kind : uint8_t {Move, Press, Sway, Release, Stop};

// A mouse of three buttons with 16-bit relative X and Y, usage page Generic Desktop, usage Mouse: what a USB mouse says of itself.
static const uint8_t kDescriptor[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02,     // three buttons, a bit each
    0x95, 0x01, 0x75, 0x05, 0x81, 0x03,                                                               // five bits of padding
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x16, 0x01, 0x80, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06,   // X and Y, -32767 to 32767, relative
    0xc0, 0xc0};

// How far apart a real wireless mouse of 125 reports a second brought its movement, one after the other in tens of microseconds: 512 of a drag by hand on this
// tablet (round 213, a 2.4 GHz receiver in a USB hub). For the plays with "unevenly" after them: the same movement, at a real mouse's times.
enum : uint32_t {kWirelessCount = 512};
static const uint16_t kWirelessGaps[kWirelessCount] = {
    806, 691, 1622, 137, 815, 725, 863, 732, 992, 1074, 988, 806, 965, 557, 819, 1221, 578, 785, 847, 889, 947, 564, 1074, 1254,
    254, 801, 1023, 552, 1148, 668, 849, 859, 720, 1487, 592, 920, 873, 894, 612, 828, 936, 828, 984, 664, 747, 1312, 719, 786,
    1019, 849, 745, 1162, 487, 1051, 445, 1018, 942, 899, 1719, 1463, 933, 886, 678, 2284, 150, 828, 1383, 768, 415, 735, 830, 959,
    799, 772, 776, 848, 1254, 906, 748, 878, 713, 923, 767, 936, 791, 922, 661, 982, 704, 959, 847, 794, 790, 1064, 577, 912,
    640, 972, 873, 810, 714, 975, 683, 1032, 790, 789, 774, 919, 666, 1064, 793, 964, 620, 950, 617, 1026, 750, 966, 588, 1046,
    563, 1089, 804, 890, 701, 978, 591, 780, 826, 1064, 792, 678, 831, 771, 814, 1151, 693, 760, 765, 1091, 590, 864, 1025, 896,
    645, 1019, 593, 1029, 714, 989, 657, 767, 802, 792, 1007, 755, 796, 804, 870, 799, 875, 1017, 797, 867, 646, 787, 748, 1178,
    687, 722, 842, 779, 811, 762, 1046, 791, 922, 1008, 543, 720, 1018, 1106, 541, 732, 787, 804, 1038, 801, 815, 846, 729, 787,
    813, 1018, 783, 871, 950, 539, 1236, 602, 736, 1169, 545, 879, 729, 880, 945, 746, 919, 674, 802, 832, 969, 783, 1050, 534,
    776, 791, 1027, 796, 766, 863, 884, 699, 1013, 842, 746, 915, 677, 777, 1026, 791, 841, 1156, 387, 1054, 634, 1033, 775, 737,
    786, 877, 727, 1048, 728, 843, 879, 729, 804, 858, 895, 752, 950, 814, 780, 772, 979, 793, 800, 815, 782, 770, 859, 955,
    775, 1052, 647, 784, 1172, 665, 814, 690, 844, 836, 800, 900, 807, 914, 768, 973, 590, 997, 793, 791, 796, 769, 815, 758,
    1013, 878, 852, 761, 811, 1027, 557, 975, 791, 1013, 601, 810, 851, 944, 815, 763, 845, 759, 1180, 633, 769, 751, 866, 775,
    757, 1009, 824, 788, 881, 816, 800, 781, 1007, 811, 754, 841, 827, 715, 1114, 738, 817, 710, 1040, 556, 1018, 789, 813, 826,
    779, 760, 901, 974, 805, 770, 839, 842, 726, 791, 1014, 785, 779, 807, 830, 986, 769, 799, 764, 950, 766, 742, 933, 907,
    759, 861, 755, 749, 811, 1014, 816, 847, 739, 861, 863, 988, 760, 736, 862, 696, 923, 685, 1039, 759, 887, 754, 795, 762,
    1029, 761, 932, 819, 1093, 840, 775, 1041, 769, 747, 821, 822, 1245, 487, 806, 858, 746, 883, 828, 796, 966, 791, 1216, 912,
    664, 838, 1003, 801, 758, 778, 841, 936, 654, 1071, 689, 776, 813, 882, 797, 957, 857, 906, 702, 750, 1039, 688, 879, 871,
    653, 908, 725, 940, 845, 860, 741, 994, 571, 1278, 563, 911, 679, 1023, 878, 781, 791, 961, 592, 859, 733, 959, 632, 1106,
    727, 819, 882, 771, 942, 963, 656, 943, 636, 899, 770, 886, 900, 777, 772, 1020, 579, 988, 856, 757, 785, 958, 702, 931,
    641, 990, 831, 983, 547, 1025, 618, 1033, 776, 874, 776, 666, 825, 1060, 758, 909, 951, 725, 635, 781, 1074, 883, 688, 927,
    658, 785, 1014, 873, 719, 986, 823, 1083,
};

struct Report {uint8_t buttons; int16_t dx, dy; Kind kind;};

inline void bytesOf(const Report &r, uint8_t out[kReportBytes])
{
    out[0] = r.buttons;
    out[1] = uint8_t(uint16_t(r.dx)), out[2] = uint8_t(uint16_t(r.dx) >> 8);
    out[3] = uint8_t(uint16_t(r.dy)), out[4] = uint8_t(uint16_t(r.dy) >> 8);
}

struct Plan {
    enum What : uint8_t {Nothing, MoveBy, Drag, Halt} what;
    int32_t dx, dy;                 // MoveBy
    uint32_t reports;               // MoveBy: over how many
    int32_t step16, amplitude;      // Drag: sixteenths of a count a report; counts from the start to the turn
    uint32_t ms;                    // Drag: how long, press to release
    bool unevenly;                  // Drag: at a wireless mouse's times
};

// What a line of text asks for. rate: 0 unless the line sets it.
inline bool parse(const char *text, uint32_t length, Plan &plan, uint32_t &rate)
{
    char line[64];
    plan = {Plan::Nothing, 0, 0, 0, 0, 0, 0, false};
    rate = 0;
    if (!text || !length || length >= sizeof line) return false;
    memcpy(line, text, length);
    line[length] = 0;
    for (char *c = line; *c; ++c)
        if (*c == '\n') *c = 0;
    const auto number = [](const char *&c, int64_t &out) {          // one decimal number after spaces; false without one
        while (*c == ' ') ++c;
        bool minus = false;
        if (*c == '-') minus = true, ++c;
        if (*c < '0' || *c > '9') return false;
        int64_t v = 0;
        while (*c >= '0' && *c <= '9') { v = v * 10 + (*c - '0'); if (v > 100000000) return false; ++c; }
        out = minus ? -v : v;
        return true;
    };
    const auto ends = [](const char *c) { while (*c == ' ') ++c; return *c == 0; };
    const char *c = line;
    int64_t a = 0, b = 0, d = 0;
    if (!strncmp(c, "rate ", 5)) {
        c += 5;
        if (!number(c, a) || !ends(c) || a < kRateLeast || a > kRateMost) return false;
        rate = uint32_t(a);
        return true;
    }
    if (!strncmp(c, "move ", 5)) {
        c += 5;
        if (!number(c, a) || !number(c, b) || !number(c, d) || !ends(c)) return false;
        if (d < 1 || d > kMoveMost || a < -32767 * d || a > 32767 * d || b < -32767 * d || b > 32767 * d) return false;   // each report carries 16 bits
        plan = {Plan::MoveBy, int32_t(a), int32_t(b), uint32_t(d), 0, 0, 0, false};
        return true;
    }
    if (!strncmp(c, "drag ", 5)) {
        c += 5;
        if (!number(c, a) || !number(c, b) || !number(c, d)) return false;
        int64_t uneven = 0;
        if (!ends(c) && (!number(c, uneven) || !ends(c) || uneven < 0 || uneven > 1)) return false;
        if (a < 1 || a > kStepMost || b < 1 || b > kAmplitudeMost || d < 1 || d > kDragMostMs) return false;
        plan = {Plan::Drag, 0, 0, 0, int32_t(a), int32_t(b), uint32_t(d), uneven == 1};
        return true;
    }
    if (!strcmp(c, "stop") || !strncmp(c, "stop ", 5)) {
        plan.what = Plan::Halt;
        return true;
    }
    return false;
}

// One entry of the record.
struct Handed {uint64_t ns; uint32_t late, seq; int16_t dx, dy; uint8_t buttons, kind;};

class Ring {                            // one writer, one reader; the writer never waits. Zeroed memory is an empty ring.
public:
    void add(const Handed &h)
    {
        const uint32_t w = __atomic_load_n(&written, __ATOMIC_RELAXED);
        if (w - __atomic_load_n(&read, __ATOMIC_ACQUIRE) >= kRing) { ++lost; return; }
        at[w % kRing] = h;
        __atomic_store_n(&written, w + 1, __ATOMIC_RELEASE);
    }
    bool next(Handed &h, uint64_t &lostNow)         // false when there is nothing more; lostNow: lines lost since the last call
    {
        lostNow = __atomic_exchange_n(&lost, 0ull, __ATOMIC_RELAXED);
        const uint32_t r = __atomic_load_n(&read, __ATOMIC_RELAXED);
        if (r == __atomic_load_n(&written, __ATOMIC_ACQUIRE)) return false;
        h = at[r % kRing];
        __atomic_store_n(&read, r + 1, __ATOMIC_RELEASE);
        return true;
    }
    uint32_t count() const { return __atomic_load_n(&written, __ATOMIC_ACQUIRE) - __atomic_load_n(&read, __ATOMIC_ACQUIRE); }
private:
    Handed at[kRing];
    uint32_t written, read;
    uint64_t lost;
};

// The player: start() a plan, then next() whenever the time has come (due()), until it says there is nothing more. One thread calls next(), any
// thread the rest, all under one lock (BaldurMouse.cpp's). It never leaves the button down: a stop or a new plan while the button is down makes
// a releasing report first, and a drag's last report releases.
class Player {                          // no constructor: the kernel gets it from IOMalloc and calls init()
public:
    void init() { memset(static_cast<void *>(this), 0, sizeof *this); rate = playRate = 125; direction = 1; }
    void setRate(uint32_t perSecond) { rate = perSecond < kRateLeast ? kRateLeast : perSecond > kRateMost ? kRateMost : perSecond; }
    uint32_t getRate() const { return rate; }
    bool playing() const { return plan.what != Plan::Nothing; }
    bool down() const { return buttons & 1; }
    uint64_t due() const { return plan.what == Plan::Drag && plan.unevenly ? began + unevenNs : began + uint64_t(sent) * 1000000000ull / playRate; }   // when the next report is due; meaningful while playing()

    // false when a plan is on and this is not a stop: one at a time (the program measures one thing).
    bool start(const Plan &p, uint64_t now)
    {
        if (p.what == Plan::Halt) {
            if (!playing() && !down()) return true;             // nothing to end
            plan = p;                                           // the next report releases (or, with the button up, ends the play)
            if (!playing() || sent == 0) began = now, sent = 0;   // a halt with nothing playing: due at once
            return true;
        }
        if (playing()) return false;
        plan = p, began = now, sent = 0, pos16 = 0, direction = 1, playRate = rate, unevenNs = 0;   // a rate set meanwhile counts from the next play
        return true;
    }

    // The report due now, if one is: true with r filled; dueAt says when it was due.
    bool next(uint64_t now, Report &r, uint64_t &dueAt)
    {
        if (!playing()) return false;
        dueAt = due();
        if (now < dueAt) return false;
        r = {buttons, 0, 0, Move};
        switch (plan.what) {
        case Plan::MoveBy: {
            const uint32_t i = sent, n = plan.reports;            // the i-th of n: what the even spread reaches by it, less what it reached before
            r.dx = int16_t(part(plan.dx, i + 1, n) - part(plan.dx, i, n));
            r.dy = int16_t(part(plan.dy, i + 1, n) - part(plan.dy, i, n));
            r.kind = Move;
            ++sent;
            if (sent >= n) plan.what = Plan::Nothing;
            break;
        }
        case Plan::Drag: {
            const uint64_t elapsedMs = (now - began) / 1000000ull;
            if (sent == 0) {                                        // the press
                buttons |= 1, r.buttons = buttons, r.kind = Press;
            } else if (elapsedMs >= plan.ms) {                      // the release
                buttons &= uint8_t(~1u), r.buttons = buttons, r.kind = Release;
                plan.what = Plan::Nothing;
            } else {                                                // a step of the sway
                const int32_t before = pos16 >> 4;                  // arithmetic shift: floor, so that the counts sent add up to the position
                pos16 += direction * plan.step16;
                if (pos16 >= plan.amplitude * 16) pos16 = plan.amplitude * 16, direction = -1;
                else if (pos16 <= -plan.amplitude * 16) pos16 = -plan.amplitude * 16, direction = 1;
                r.dx = int16_t((pos16 >> 4) - before), r.kind = Sway;
            }
            unevenNs += kWirelessGaps[sent % kWirelessCount] * 10000ull;
            ++sent;
            break;
        }
        case Plan::Halt:
            if (down()) buttons &= uint8_t(~1u), r.buttons = buttons, r.kind = Release;
            else r.kind = Stop;
            plan.what = Plan::Nothing;
            ++sent;
            break;
        case Plan::Nothing:
            return false;
        }
        ++seq;
        return true;
    }
    uint32_t sequence() const { return seq; }   // reports so far, all plays: the number of the last one

private:
    static int32_t part(int32_t whole, uint32_t i, uint32_t n) { return int32_t((int64_t(whole) * int64_t(i)) / int64_t(n)); }   // towards zero; the sum of the parts is whole
    Plan plan;
    uint32_t rate, playRate;
    uint64_t began, unevenNs;       // unevenNs: from the first report to the one due, when they do not come evenly
    uint32_t sent, seq;
    int32_t pos16, direction;
    uint8_t buttons;
};

}  // namespace baldur_mouse
