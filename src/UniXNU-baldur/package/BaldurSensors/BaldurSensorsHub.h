// SPDX-License-Identifier: BSD-2-Clause-Patent
// A sensor's life at the DSP's sensor hub (QMI service 400): find it, stream it while it is wanted, switch it off. One request at a
// time; each has two seconds, failures wait longer and longer and end after a while. No kernel: tests/logic_host.cpp runs it against a model.
#pragma once
#include <stdint.h>
#include "SensorsFixed.h"
#include "SensorsSsc.h"

namespace baldur_sensors {

struct Kind {
    const char *type;                                               // as the hub calls it
    const char *found, *missing;                                    // for the log
    uint8_t least;                                                  // numbers in a sample
    bool onChange;                                                  // it speaks when its value changes: once it has, silence is no failure
    uint32_t event = SSC_MSG_SENSOR_EVENT;                          // the message its values come in
};
constexpr Kind kAccelerometer = {"accel", "accelerometer found, sensors of that kind", "no accelerometer yet, searches", 3, false};
constexpr Kind kLightSensor = {"ambient_light", "light sensor found, sensors of that kind", "no light sensor yet, searches", 1, true};
constexpr Kind kMagnetSensor = {"hall", "magnet sensor found, sensors of that kind", "no magnet sensor yet, searches", 1, true, SSC_MSG_HALL_EVENT};

class Hub {
public:
    enum State : uint8_t {Absent, Unknown, Known, On, GaveUp};
    struct Sample {int32_t x, y, z;};                               // mm/s2; of the light sensor: x, millilux; of the magnet's: x near, y status
    struct Ops {
        bool (*send)(const uint8_t *data, uint32_t length);
        void (*log)(const char *what, int64_t detail);
        void (*sample)(const Sample &s, uint64_t ms);
    };

private:
    enum Request : uint8_t {None, Find, Start, Stop};
    static constexpr uint32_t kAnswerMs = 2000, kFindMs = 5000, kFirstMs = 4000, kBackoffMs = 1000, kBackoffMost = 60000;
    static constexpr uint32_t kOthersLogged = 8;
    static constexpr uint32_t kFailuresMost = 24;                   // in a row: two minutes of searching, or a quarter of an hour of the rest

    const Ops *ops_ = nullptr;
    const Kind *kind_ = &kAccelerometer;
    State state_ = Absent;
    Request pending_ = None;
    bool dirty_ = false;                                            // the hub may still stream although it is not wanted or not known
    bool fed_ = false;                                              // a sample has come since the last start
    uint16_t transaction_ = 0;
    uint32_t hz_ = 10, failures_ = 0, searches_ = 0;
    uint64_t sentAt_ = 0, notBefore_ = 0, lastSample_ = 0;
    SscSuid sensor_ = {};

    void failed(const char *what, int64_t detail, uint64_t ms)
    {
        ++failures_;
        ++failures;
        if (failures_ <= 6 || !(failures_ % 8)) ops_->log(what, detail);
        uint32_t wait = kBackoffMs;
        for (uint32_t i = 1; i < failures_ && wait < kBackoffMost; ++i) wait *= 2;
        notBefore_ = ms + (wait < kBackoffMost ? wait : kBackoffMost);
        if (failures_ < kFailuresMost || state_ == GaveUp) return;
        state_ = GaveUp;
        ops_->log("given up for this boot, failures in a row", failures_);
    }

    bool request(Request what, uint64_t ms)
    {
        uint8_t payload[48], message[128], frame[160];
        uint32_t length = 0, id = SSC_MSG_DISABLE_REQ;
        if (what == Find) {
            length = ssc_build_suid_req(payload, sizeof payload, kind_->type, 1, 1);
            id = SSC_MSG_SUID_REQ;
        } else if (what == Start && kind_->onChange && !(failures_ & 1)) {     // has no payload; after a failure asked for by a rate instead
            id = SSC_MSG_ON_CHANGE_CONFIG;
        } else if (what == Start) {
            length = ssc_build_sensor_config(payload, sizeof payload, sfx_float_from_ratio(hz_, 1));
            id = SSC_MSG_SENSOR_CONFIG;
        }
        if (!length && (id == SSC_MSG_SUID_REQ || id == SSC_MSG_SENSOR_CONFIG)) return false;
        length = ssc_build_request(message, sizeof message, what == Find ? &ssc_suid_lookup : &sensor_, id, SSC_DELIVERY_WAKEUP, payload, length, -1);
        if (length) length = ssc_build_qmi_request(frame, sizeof frame, ++transaction_ ? transaction_ : ++transaction_, message, length, -1);
        if (!length || !ops_->send(frame, length)) {
            failed("a request could not be sent", what, ms);
            return false;
        }
        pending_ = what;
        sentAt_ = ms;
        if (what == Start) {
            dirty_ = true;
            fed_ = false;
        }
        ++requests;
        return true;
    }

    void answered(const SscQmi &m, uint64_t ms)
    {
        SscResponse r;
        if (pending_ == None || m.transaction != transaction_) return;
        const Request what = pending_;
        const bool good = !ssc_qmi_response(&m, &r) && ssc_response_ok(&r);
        pending_ = None;
        if (what == Stop) {                                         // a refusal too means that nothing is streaming
            dirty_ = false;
            if (state_ == On) state_ = Known;
        }
        if (!good) {
            if (what != Stop) failed(what == Find ? "the hub refuses the search" : "the hub refuses the stream", r.error, ms);
            return;
        }
        if (what == Find) notBefore_ = ms + kFindMs;                // the sensor comes in an event of its own, or is asked for again
        if (what == Start) {
            state_ = On;
            lastSample_ = ms;
        }
    }

    void found(const SscEvent &e, uint64_t ms)
    {
        SscSuidEvent list;
        if (ssc_parse_suid_event(e.payload, e.length, &list) || !list.count) return;
        if (state_ != Unknown && state_ != GaveUp) return;
        sensor_ = list.suid[0];
        state_ = Known;
        failures_ = 0;
        notBefore_ = ms;
        ops_->log(kind_->found, list.count);
    }

    bool value(const SscEvent &e, Sample *s) const
    {
        if (e.msg_id == SSC_MSG_HALL_EVENT) {
            SscHallEvent h;
            if (ssc_parse_hall_event(e.payload, e.length, &h)) return false;
            *s = {h.type == SSC_HALL_NEAR, int32_t(h.status), 0};
            return true;
        }
        SscSensorEvent v;
        if (ssc_parse_sensor_event(e.payload, e.length, &v) || v.count < kind_->least) return false;
        *s = {sfx_milli(v.data[0]), v.count > 1 ? sfx_milli(v.data[1]) : 0, v.count > 2 ? sfx_milli(v.data[2]) : 0};
        return true;
    }

    void event(const SscEvent &e, uint64_t ms)
    {
        if (e.msg_id == SSC_MSG_ERROR_EVENT) {
            int64_t error = -1;
            (void)ssc_parse_error_event(e.payload, e.length, &error);
            if (state_ == On) state_ = Known;
            failed("the hub reports an error", error, ms);
            return;
        }
        if (e.msg_id != kind_->event) {                             // the sensor's setting, its calibration
            if (others++ < kOthersLogged) ops_->log("an event other than a sample, id", e.msg_id);
            return;
        }
        Sample s = {};
        if (!value(e, &s)) return;
        if (!dirty_) return;                                        // a late one of a stream that is off
        lastSample_ = ms;
        failures_ = 0;
        ++samples;
        fed_ = true;
        ops_->sample(s, ms);
    }

public:
    uint32_t requests = 0, samples = 0;
    uint32_t answers = 0, events = 0, others = 0, lastEvent = 0, failures = 0;    // for the log
    uint16_t lastAnswer = 0;                                        // the transaction; requests counts ours

    void begin(const Ops *ops, uint32_t hz, const Kind *kind = &kAccelerometer)
    {
        ops_ = ops;
        kind_ = kind;
        hz_ = hz < 5 ? 5 : hz > 50 ? 50 : hz;
    }
    State state() const {return state_;}
    bool waiting() const {return pending_ != None;}
    bool streaming() const {return state_ == On;}
    // What it said last can still be believed. A sample may come before the answer to the request: not the same as streaming.
    bool alive() const {return state_ != Absent && state_ != GaveUp;}
    // Nothing is asked of the hub and nothing streams, as far as this side knows.
    bool idle() const {return pending_ == None && !dirty_;}

    // The service came, went or moved: the hub has forgotten this client.
    void service(bool there)
    {
        state_ = there ? Unknown : Absent;
        pending_ = None;
        dirty_ = false;
        failures_ = searches_ = 0;
        notBefore_ = 0;
    }

    void receive(const uint8_t *data, uint32_t length, uint64_t ms)
    {
        SscQmi m;
        if (state_ == Absent || ssc_qmi_parse(data, length, &m)) return;
        if (m.type == SSC_QMI_RESPONSE) {
            ++answers;
            lastAnswer = m.transaction;
            if (m.message == SSC_QMI_REQ) answered(m, ms);
            return;
        }
        int named = 0;
        uint64_t client = 0;
        const uint8_t *message = nullptr;
        uint32_t size = 0;
        SscEvents list;
        SscEvent e;
        if (m.type != SSC_QMI_INDICATION || (m.message != SSC_QMI_REPORT && m.message != SSC_QMI_JUMBO_REPORT) ||
            ssc_qmi_report(&m, &named, &client, &message, &size) || ssc_events_open(&list, message, size) || !list.has_suid) return;
        const bool search = ssc_suid_equal(&list.suid, &ssc_suid_lookup) != 0;
        if (!search && !ssc_suid_equal(&list.suid, &sensor_)) return;
        while (ssc_events_next(&list, &e) == 1) {
            ++events;
            lastEvent = e.msg_id;
            if (!search) event(e, ms);
            else if (e.msg_id == SSC_MSG_SUID_EVENT) found(e, ms);
        }
    }

    // Often, and after every message. wanted: somebody looks at the screen.
    void tick(uint64_t ms, bool wanted)
    {
        if (state_ == Absent) return;
        if (pending_ != None) {
            if (ms < sentAt_ || ms - sentAt_ < kAnswerMs) return;
            const Request what = pending_;
            pending_ = None;
            if (what == Stop) dirty_ = false;                       // asked once; what still comes is ignored
            if (what == Stop && state_ == On) state_ = Known;
            failed("no answer to request", what, ms);
        }
        if (state_ == On && wanted && !(fed_ && kind_->onChange) && ms > lastSample_ && ms - lastSample_ > kFirstMs) {
            state_ = Known;                                         // the first events can get lost: off and on again (seen on the Pad 8 Pro)
            failed("no samples, switched off and on again; so far", samples, ms);
        }
        if (ms < notBefore_) return;
        if (dirty_ && (!wanted || state_ == Known || state_ == GaveUp)) {
            (void)request(Stop, ms);
            return;
        }
        if (!wanted) return;
        if (state_ == Unknown) {
            if (searches_++) {
                failed(kind_->missing, searches_ - 1, ms);
                if (state_ == GaveUp) return;
            }
            (void)request(Find, ms);
        } else if (state_ == Known) {
            (void)request(Start, ms);
        }
    }
};

}  // namespace baldur_sensors
