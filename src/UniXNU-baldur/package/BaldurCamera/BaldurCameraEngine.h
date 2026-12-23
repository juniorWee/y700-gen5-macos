// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// One camera from cold to pictures and back to cold. The order: the sensor alone, who must say who it is; then the way to memory; the sensor
// sends last. Back in the opposite order, whatever failed: stop() is always right and always enough.
#include "BaldurCameraPath.h"
#include "BaldurCameraPicture.h"
#include "BaldurCameraSensor.h"
#include "BaldurCameraSmmu.h"

void baldur_camera_guard(bool enter);                                      // around everything that touches the ring; the owner of the ring gives it

namespace {

struct Memory {
    uint8_t *frames;                                                // kFrameBytes
    uint64_t *tables;                                               // kTableBytes, a page boundary
    Place frameAt, tableAt;
};

struct Options {
    unsigned stop;                                                  // end after this step, 0: do not
    uint32_t mains;                                                 // Hz, 0: lamps do not matter
    bool wideBus, focus;
    uint32_t panel;                                                 // degrees the picture on the panel is turned by
    uint32_t turn;                                                  // quarter turns to tell programs; over 3: worked out
};

class Engine {
public:
    enum Event {Nothing, Stored, Dead};
    Rails rails = {};
    Path path = {};
    Translation smmu = {};
    Sensor sensor = {};
    Ring ring = {};
    BaldurCameraFrame about[kBaldurCameraSlots] = {};               // each buffer's frame, under the guard

private:
    static constexpr uint8_t kFill = 0xa5;                          // a frame's first and last bytes before it comes
    static constexpr uint32_t kEdge = 64;

    const Memory *memory_ = nullptr;
    Options options_ = {};
    unsigned camera_ = 0;
    uint32_t proven_ = 0;                                           // cameras that gave a frame since the system started
    bool on_ = false, pattern_ = false, strideKnown_ = false, said_ = false;
    uint32_t stride_ = 0, frames_ = 0, events_ = 0, starts_ = 0, ends_ = 0, torn_ = 0, lost_ = 0, stale_ = 0, rearms_ = 0, silent_ = 0, receiver_ = 0, armedAt_ = 0;
    uint32_t moves_ = 0, movedAt_ = 0;
    uint64_t powered_ = 0, streaming_ = 0, lastStored_ = 0, startTicks_ = 0;
    Exposure exposure_ = {};
    Focus focus_ = {};
    bool lens_ = false;
    struct Setting {uint32_t us, gain;} setting_[4] = {};
    Light light_ = {};

    const Board &board() const {return kCameras[camera_];}
    uint8_t *slot(int n) const {return memory_->frames + uint32_t(n) * kSlotBytes;}
    uint32_t tail() const {return (strideKnown_ ? stride_ : packedLine(board().width)) * board().height - kEdge;}
    static bool filled(const uint8_t *p, uint32_t bytes)
    {
        for (uint32_t i = 0; i < bytes; ++i) if (p[i] != kFill) return false;
        return true;
    }

    void mark(int n) const
    {
        uint8_t *p = slot(n);
        const uint32_t end = strideKnown_ ? tail() + kEdge : paddedLine(board().width) * board().height;
        memset(p, kFill, kEdge);
        memset(p + tail(), kFill, end - tail());
        camera_fresh(p, kEdge);
        camera_fresh(p + tail(), end - tail());
    }
    bool whole(int n) const
    {
        const uint8_t *p = slot(n);
        camera_fresh(p, kEdge);
        camera_fresh(p + tail(), kEdge);
        return !filled(p, kEdge) && !filled(p + tail(), kEdge);
    }
    static uint32_t address(int n) {return kWindow + uint32_t(n) * kSlotBytes;}
    void queue(int n) const
    {
        mark(n);
        path.queue(address(n));
    }

    // The write master has finished a frame. Usually it is the oldest address's.
    bool take()
    {
        int found = -1;
        for (unsigned i = 0; i < ring.queued(); ++i) if (whole(ring.queued(i))) found = int(i);
        const int slotNumber = found < 0 ? Ring::kNone : ring.queued(unsigned(found));
        if (found < 0) ++torn_;
        else lost_ += uint32_t(found);
        for (int i = found < 0 ? 1 : found; i > 0; --i) {           // those before it are used up too
            const int n = ring.queued(0);
            baldur_camera_guard(true);
            ring.again(n);
            baldur_camera_guard(false);
            if (n >= 0) queue(n);
        }
        if (slotNumber == Ring::kNone) return false;

        const Board &b = board();
        uint8_t *frame = slot(slotNumber);
        if (!frames_) camera_detail("%s: first frame %u ms after the sensor's start", b.name, msSince(streaming_));
        if (!strideKnown_) {
            const uint32_t packed = packedLine(b.width) * b.height, padded = paddedLine(b.width) * b.height;
            camera_fresh(frame + packed - kEdge, padded - packed + kEdge);
            stride_ = padded > packed && filled(frame + packed, padded - packed) ? packedLine(b.width) : paddedLine(b.width);
            strideKnown_ = true;
            camera_detail("%s: lines are %u bytes apart", b.name, stride_);
        }
        camera_fresh(frame, size_t(stride_) * b.height);
        proven_ |= 1u << camera_;
        const Setting shown = setting_[(frames_ + 2) & 3];
        ++frames_;
        BaldurCameraFrame d = {};
        d.abi = kBaldurCameraAbi;
        d.camera = camera_;
        d.slot = uint32_t(slotNumber);
        d.sequence = frames_;
        d.width = b.width;
        d.height = b.height;
        d.stride = stride_;
        d.bytes = stride_ * b.height;
        d.bayer = b.bayer;
        d.black = kRawBlack;
        d.gain = shown.gain;
        d.exposure = shown.us;
        d.turn = options_.turn < 4 ? options_.turn : uprightTurn(camera_, options_.panel);
        d.flags = pattern_ ? kBaldurCameraPattern : 0;
        d.lost = lost_ + torn_;
        d.start = startTicks_;
        baldur_camera_guard(true);
        about[slotNumber] = d;
        ring.done(slotNumber);
        const int following = ring.queue();
        baldur_camera_guard(false);
        if (following != Ring::kNone) queue(following);
        else camera_log("no free buffer: this cannot happen");
        adjust({frame, b.width, b.height, stride_, b.bayer});
        return true;
    }

    // From this frame to the exposure and the lens of a later one. The frame may be the program's by now; both only read.
    void adjust(const Frame &frame)
    {
        if (!pattern_) {
            if (frames_ % 4 == 3) {
                light_ = measure(frame);
                if (exposure_.next(light_)) {
                    ++moves_;
                    movedAt_ = frames_;
                    (void)sensor.expose(exposure_.lines(), exposure_.gain());
                }
            }
            if (lens_) {
                const uint32_t sharp = focus_.wants() ? sharpness(frame) : 0;
                const uint16_t to = focus_.next(sharp, frames_ - movedAt_ >= 8);
                if (to && !sensor.lensTo(to)) {
                    camera_log("the lens motor does not answer any more: the lens stays");
                    lens_ = false;
                }
            }
        }
        setting_[frames_ & 3] = {exposure_.us(), exposure_.gain()};
    }

public:
    bool open() {return rails.open();}
    bool isOn() const {return on_;}
    const Light &light() const {return light_;}
    uint32_t frames() const {return frames_;}
    uint32_t lost() const {return lost_ + torn_;}

    // Power to the sensor alone, its number, and power off again.
    bool identify(unsigned camera)
    {
        const uint64_t start = camera_us();
        gCareful = true;
        sensor.look(camera, rails, "before");
        const bool ok = sensor.powerOn(camera, rails) && sensor.identify();
        sensor.powerOff(rails);
        sensor.look(camera, rails, "after");
        camera_log("%s: %s, it had power for %u ms", kCameras[camera].name, ok ? "found" : "NOT FOUND", msSince(start));
        return ok;
    }

    // Returns with the sensor sending, or false: then stop() is due.
    bool start(unsigned camera, bool pattern, const SensorTables &tables, const Memory &memory, const Options &options)
    {
        memory_ = &memory;
        options_ = options;
        camera_ = camera;
        pattern_ = pattern;
        const Board &b = board();
        on_ = true;
        gCareful = !(proven_ >> camera & 1);
        powered_ = camera_us();
        strideKnown_ = packedLine(b.width) == paddedLine(b.width);
        stride_ = paddedLine(b.width);
        said_ = lens_ = false;
        frames_ = events_ = starts_ = ends_ = torn_ = lost_ = stale_ = rearms_ = silent_ = receiver_ = armedAt_ = moves_ = movedAt_ = 0;
        light_ = {};
        focus_ = Focus();
        exposure_.begin(b, options.mains);
        for (Setting &s : setting_) s = {exposure_.us(), exposure_.gain()};
        if (!tables.part[0].rows) {
            camera_log("%s: this kernel was built without its register tables, no pictures", b.name);
            return false;
        }
        if (!sensor.powerOn(camera, rails) || !sensor.identify()) return false;
        if (!path.on(camera, rails, options.wideBus, options.stop)) return false;

        next("10 the camera's window to memory");
        if (!buildWindow(memory.tables, memory.tableAt, memory.frameAt)) {
            camera_log("a page of the frame buffers has no address");
            return false;
        }
        camera_fresh(memory.tables, kTableBytes);
        if (!smmu.on(memory.tableAt(0)) || ends(10)) return false;

        baldur_camera_guard(true);
        ring.clear();
        const int first = ring.queue(), second = ring.queue();
        baldur_camera_guard(false);
        mark(first);
        mark(second);
        if (!path.ready(address(first), address(second)) || ends(11)) return false;

        next("12 the sensor's registers");
        if (!sensor.prepare(tables, pattern) || !sensor.expose(exposure_.lines(), exposure_.gain())) return false;
        if (options.focus && !pattern && b.lensAddress) lens_ = sensor.lensOn() && sensor.lensTo(Focus::Rest);
        if (ends(12)) return false;

        next("13 the sensor sends");
        (void)path.look();                                          // what is left from the setup
        if (!sensor.stream()) return false;
        streaming_ = lastStored_ = camera_us();
        startTicks_ = camera_ticks();
        return true;
    }

    // Once a millisecond while a frame is due. Dead: nothing comes any more.
    Event poll()
    {
        const Path::Seen seen = path.look();
        const uint64_t now = camera_us();
        Event event = Nothing;
        receiver_ |= seen.receiver;
        ends_ += seen.ended;
        if (seen.stored) {
            if (now - lastStored_ < 1000) ++stale_;                 // a frame takes 33 ms: this is an old message
            else {
                lastStored_ = now;
                armedAt_ = starts_;
                ++events_;
                silent_ = 0;
                if (take()) event = Stored;
            }
        } else if (now - lastStored_ >= 150000 * uint64_t(silent_ + 1)) {
            ++silent_;
            if (events_ && starts_ - armedAt_ > 2) {                // frames begin and use up addresses, but none is stored: it has lost some
                ++rearms_;
                armedAt_ = starts_;
                for (unsigned i = 0; i < ring.queued(); ++i) queue(ring.queued(i));
            }
            if (!said_ && (events_ || silent_ == 10)) {
                said_ = true;
                camera_log("%s: no frame for %u ms after %u (starts %u, ends %u, receiver %08x)", board().name, 150 * silent_, frames_, starts_, ends_, receiver_);
                (void)smmu.fault("no frame");
            }
            if (silent_ >= 20) event = Dead;
        }
        if (seen.started) {                                         // after the frame before was handed out
            startTicks_ = camera_ticks();
            ++starts_;
        }
        return event;
    }
    // Until something can happen: a frame's end comes 32 ms after the last one's, the next start 1 ms after it.
    uint32_t pauseUs() const
    {
        const uint64_t since = camera_us() - lastStored_;
        return events_ && since > 4000 && since < 25000 ? 5000 : 1000;
    }

    void stop()
    {
        if (!on_) return;
        if (streaming_) {
            camera_log("%s: %u frames in %u ms (%u stored, %u not whole, %u overwritten, %u stale, %u re-armed; starts %u, ends %u, receiver %08x)", board().name,
                       frames_, msSince(streaming_), events_, torn_, lost_, stale_, rearms_, starts_, ends_, receiver_);
            if (!pattern_ && frames_ > 3) {
                camera_log("%s: light %u/%u/%u, contrast %u, %u of 1000 white; %u us, gain %u/256, %u changes; lens %u%s", board().name, light_.red, light_.green,
                           light_.blue, light_.brightest - light_.darkest, light_.clipped, exposure_.us(), exposure_.gain(), moves_, focus_.at(),
                           lens_ ? focus_.holds() ? " sharp" : " seeking" : " (fixed)");
            }
        }
        path.quiet();
        sensor.lensOff();
        sensor.quiet();
        (void)smmu.fault("end");
        smmu.off();
        sensor.powerOff(rails);
        path.off();
        baldur_camera_guard(true);
        ring.clear();
        baldur_camera_guard(false);
        memset(memory_->frames, 0, kFrameBytes);                    // no picture stays in memory
        camera_fresh(memory_->frames, kFrameBytes);
        camera_log("%s: off after %u ms", board().name, msSince(powered_));
        streaming_ = 0;
        on_ = false;
    }

    // The colour bars' mean values, eight of them: what the first test has to show. Only for a pattern.
    void logBars()
    {
        baldur_camera_guard(true);
        const int n = ring.hold();
        baldur_camera_guard(false);
        if (n == Ring::kNone || !pattern_) return;
        const Board &b = board();
        const Frame f = {slot(n), b.width, b.height, stride_, b.bayer};
        for (uint32_t bar = 0; bar < 8; ++bar) {
            const Light l = measure(f, 125 * bar + 30, 125 * bar + 95);
            camera_log("%s: bar %u: red %u green %u blue %u (0-959)", b.name, bar, l.red, l.green, l.blue);
        }
        baldur_camera_guard(true);
        ring.release();
        baldur_camera_guard(false);
    }

private:
    bool ends(unsigned step) const
    {
        if (options_.stop != step) return false;
        camera_log("baldur-camera-stop=%u: ends here", step);
        return true;
    }
};

}  // namespace
