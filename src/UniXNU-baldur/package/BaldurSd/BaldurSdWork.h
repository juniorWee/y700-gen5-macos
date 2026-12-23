// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Who does what: one thread owns the slot, takes requests in their order and watches the card switch. A second one tells macOS that a card
// came or went, so that a slow answer from there never keeps the first one from working.
// Gate: a lock with sleep and wake. Owner: copy(), finish(), tell(). Both exist twice, for the kernel and for the tests.
#include "BaldurSdSlot.h"

namespace {

struct Ask {bool done = false; Sd result = Sd::Ok;};

struct Job {
    enum Kind : uint8_t {Read, Write, Flush, Eject} kind = Read;
    uint64_t lba = 0, blocks = 0;
    void *memory = nullptr;
    void *whom[3] = {};                                 // whoever is told the end
    Ask *ask = nullptr;                                 // or waits for it
};

struct Medium {                                         // what macOS is told about the card
    uint64_t sectors = 0;
    bool readOnly = false;
    char name[8] = {};
};

template <class Gate, class Owner> class Work {
    // Threads that ask wait for a free place among the first kJobs - kKept. A request that comes out of finish(), so from the slot's own thread,
    // may not wait; it takes the place of the one just ended, or a kept one.
    static constexpr unsigned kJobs = 64, kKept = 16;
    static constexpr uint32_t kPollMs = 200, kSettleMs = 300;
    enum class State : uint8_t {Empty, Here, Useless, Ejected};

    Slot &slot_;
    Owner &owner_;
    Gate gate_;
    Job jobs_[kJobs];
    unsigned first_ = 0, count_ = 0;
    State state_ = State::Empty;                        // the slot's thread alone
    bool open_ = false, closing_ = false, closed_ = false;      // these and below: under the gate
    uint32_t card_ = 0, told_ = 0;                      // running number of the card, and of the one macOS knows of
    Medium medium_;
    unsigned level_ = 0;
    uint64_t lastUse_ = 0, idleUs_ = 0;
    struct {uint64_t reads, readBlocks, writes, writtenBlocks, failures, rests;} sums_ = {};

    void answer(Job &job, Sd why, uint64_t bytes)
    {
        if (!job.ask) {
            owner_.finish(job, why, bytes);
            return;
        }
        gate_.lock();
        job.ask->result = why;
        job.ask->done = true;
        gate_.wake(job.ask);
        gate_.unlock();
    }

    void shut(State state)                              // no card for macOS any more; whoever waits hears it
    {
        gate_.lock();
        const bool was = open_;
        open_ = false;
        gate_.wake(&told_);
        gate_.wake(&count_);
        while (count_) {
            Job job = jobs_[first_];
            first_ = (first_ + 1) % kJobs;
            --count_;
            gate_.unlock();
            answer(job, job.kind == Job::Eject ? Sd::Ok : Sd::Gone, 0);
            gate_.lock();
        }
        gate_.unlock();
        state_ = state;
        if (was) {
            sd_log("%llu reads (%llu KB), %llu writes (%llu KB), %llu failed, %llu rests", number(sums_.reads), number(sums_.readBlocks / 2),
                   number(sums_.writes), number(sums_.writtenBlocks / 2), number(sums_.failures), number(sums_.rests));
        }
    }

    void lost(const char *why)
    {
        sd_log("card gone (%s)", why);
        slot_.remove();
        shut(State::Empty);
    }

    // After an error that the card did not recover from: once from the beginning. What it has acknowledged is written, so nothing is lost by it.
    void revive(Sd why)
    {
        sd_log("the card is %s: power off and on", word(why));
        const Sd again = slot_.wake();
        if (again == Sd::Ok) return;
        if (again == Sd::Gone || again == Sd::Changed) {
            lost(word(again));
            return;
        }
        sd_log("the card does not come back (%s); it is left alone until it is pulled", word(again));
        slot_.remove();
        shut(State::Useless);
    }

    void serve(Job &job)
    {
        if (state_ != State::Here) {
            answer(job, job.kind == Job::Eject ? Sd::Ok : Sd::Gone, 0);
            return;
        }
        if (job.kind == Job::Eject) {
            const Sd why = slot_.flush();
            if (why != Sd::Ok && why != Sd::Gone) sd_log("eject: the card is %s", word(why));
            slot_.remove();
            sd_log("ejected: the card has no power and can be pulled");
            shut(State::Ejected);
            answer(job, why == Sd::Gone ? Sd::Ok : why, 0);
            return;
        }
        if (job.kind != Job::Flush && slot_.resting()) {
            const Sd why = slot_.wake();
            if (why != Sd::Ok) {
                if (why == Sd::Gone || why == Sd::Changed) lost(word(why));
                else {
                    sd_log("the card does not wake up (%s)", word(why));
                    shut(State::Useless);
                }
                answer(job, Sd::Gone, 0);
                return;
            }
        }
        Sd why = Sd::Ok;
        uint64_t done = 0;
        if (job.kind == Job::Flush) {
            why = slot_.flush();
        } else {
            const bool write = job.kind == Job::Write;
            if (write && level_ < 3) why = Sd::Refused;
            const uint32_t most = owner_.poolBytes / 512;
            while (done < job.blocks && why == Sd::Ok) {
                const uint32_t part = job.blocks - done < most ? uint32_t(job.blocks - done) : most;
                if (write && !owner_.copy(job, done * 512, owner_.pool, part * 512)) why = Sd::Refused;
                if (why == Sd::Ok) why = slot_.transfer(write, job.lba + done, part, owner_.pool);
                if (why == Sd::Ok && !write && !owner_.copy(job, done * 512, owner_.pool, part * 512)) why = Sd::Refused;
                if (why == Sd::Ok) done += part;
            }
            ++(write ? sums_.writes : sums_.reads);
            (write ? sums_.writtenBlocks : sums_.readBlocks) += done;
        }
        if (why != Sd::Ok) ++sums_.failures;
        answer(job, why, done * 512);
        if (why == Sd::Gone) lost("during a request");
        else if (why == Sd::Power || slot_.lame()) revive(why);
    }

    void arrive()
    {
        for (uint32_t ms = 0; ms < kSettleMs; ms += 20) {
            if (!slot_.present()) return;
            sd_pause(20000);
        }
        sd_log("a card is there");
        const Sd why = slot_.insert();
        if (why == Sd::Gone) {
            slot_.remove();
            return;
        }
        if (why != Sd::Ok) {
            sd_log("this card is not used: %s", word(why));
            slot_.remove();
            state_ = State::Useless;
            return;
        }
        if (level_ == 1) {
            slot_.look();
            slot_.remove();
            sd_log("looked at: the card has no power again. Pull it and put it in for another look");
            state_ = State::Useless;
            return;
        }
        sums_ = {};
        state_ = State::Here;
        lastUse_ = sd_now();
        gate_.lock();
        medium_.sectors = slot_.card().sectors;
        medium_.readOnly = level_ < 3 || slot_.card().readOnly;
        memcpy(medium_.name, slot_.card().product, sizeof slot_.card().product);
        ++card_;
        open_ = true;
        gate_.wake(&told_);
        gate_.unlock();
    }

    void watch()
    {
        switch (state_) {
        case State::Empty:
            if (slot_.present()) arrive();
            break;
        case State::Here:
            if (!slot_.present() && slot_.gone()) {
                lost("pulled");
            } else if (idleUs_ && !slot_.resting() && sd_now() - lastUse_ > idleUs_) {
                const Sd why = slot_.rest();
                lastUse_ = sd_now();
                if (why == Sd::Ok) ++sums_.rests;
                else if (why == Sd::Gone) lost("while idle");
                else revive(why);
            } else if (!slot_.resting() && sd_now() - lastUse_ > 100000) {
                slot_.doze();
            }
            break;
        case State::Useless:
        case State::Ejected:
            if (!slot_.present() && slot_.gone()) {
                sd_log("the card is pulled");
                state_ = State::Empty;
            }
            break;
        }
    }

    // Under the gate. false: no card, or no place for a thread that may not wait.
    bool enter(const Job &job)
    {
        const bool own = gate_.isWorker();
        for (;;) {
            if (!open_) return false;
            if (count_ < (own ? kJobs : kJobs - kKept)) break;
            if (own) return false;
            gate_.sleep(&count_, 0);
        }
        jobs_[(first_ + count_) % kJobs] = job;
        ++count_;
        gate_.wake(&state_);
        return true;
    }

public:
    Work(Slot &slot, Owner &owner) : slot_(slot), owner_(owner) {}

    bool prepare(unsigned level, uint32_t idleSeconds)
    {
        level_ = level;
        idleUs_ = uint64_t(idleSeconds) * 1000000;
        return gate_.make();
    }

    void run()                                          // the slot's thread
    {
        gate_.becomeWorker();
        for (;;) {
            Job job;
            bool have = false;
            gate_.lock();
            if (!count_ && !closing_) gate_.sleep(&state_, kPollMs);
            if (count_) {
                job = jobs_[first_];
                first_ = (first_ + 1) % kJobs;
                --count_;
                have = true;
                gate_.wake(&count_);
            }
            const bool end = !have && closing_;
            gate_.unlock();
            if (have) {
                serve(job);
                lastUse_ = sd_now();
            }
            if (end) break;
            watch();
        }
        if (state_ == State::Here) {
            const Sd why = slot_.flush();
            sd_log("the system goes down: the card is %s", why == Sd::Ok ? "written out" : word(why));
        }
        slot_.end();
        shut(State::Useless);
        gate_.lock();
        closed_ = true;
        gate_.wake(&closed_);
        gate_.unlock();
    }

    void tell()                                         // the other thread
    {
        gate_.lock();
        while (!closing_) {                             // nobody is told that a card went because the system goes down
            const uint32_t now = open_ ? card_ : 0;
            if (now == told_) {
                gate_.sleep(&told_, 0);
                continue;
            }
            const bool gone = told_ != 0;               // another card: first the old one goes
            told_ = gone ? 0 : now;
            gate_.unlock();
            owner_.tell(!gone);
            gate_.lock();
        }
        gate_.unlock();
    }

    bool medium(Medium *out)                            // false: no card
    {
        gate_.lock();
        const bool open = open_;
        *out = medium_;
        gate_.unlock();
        return open;
    }

    Sd submit(const Job &job)                           // finish() comes later if this says Ok, else never
    {
        gate_.lock();
        const bool in = enter(job);
        gate_.unlock();
        return in ? Sd::Ok : Sd::Gone;
    }

    Sd ask(typename Job::Kind kind)                     // and wait
    {
        Job job;
        Ask ask;
        job.kind = kind;
        job.ask = &ask;
        if (gate_.isWorker()) {
            serve(job);
            return ask.result;
        }
        gate_.lock();
        if (!enter(job)) {
            ask.result = kind == Job::Eject ? Sd::Ok : Sd::Gone;
            ask.done = true;
        }
        while (!ask.done) gate_.sleep(&ask, 0);
        gate_.unlock();
        return ask.result;
    }

    // Before restart and power-off: what is queued, the card's own work, power off. false: not through in this time.
    bool close(uint32_t limitMs)
    {
        gate_.lock();
        closing_ = true;
        gate_.wake(&state_);
        gate_.wake(&told_);
        for (uint32_t ms = 0; ms < limitMs && !closed_; ms += 10) gate_.sleep(&closed_, 10);
        const bool done = closed_;
        gate_.unlock();
        return done;
    }
};

}  // namespace
