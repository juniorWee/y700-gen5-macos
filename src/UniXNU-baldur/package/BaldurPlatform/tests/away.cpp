// SPDX-License-Identifier: BSD-2-Clause-Patent
// Away.h: whoever comes last ends the record, once, in every order; and two threads that meet at the end of the wait agree who was late.
#include "../Away.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
using namespace baldur_away;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main()
{
    Away a;
    CHECK(!a.back());                                           // nobody was away
    a.begin(); CHECK(a.back() && !a.back());                    // the usual way
    a.begin(), a.another(); CHECK(!a.back() && a.back());       // the radio is late: the sleep's own end does not end the record
    a.begin(); CHECK(a.back()); a.another(); CHECK(a.back());   // it was done just before it was counted: the record ends all the same
    a.begin(), a.another(), a.begin(); CHECK(a.back());         // a new sleep starts anew

    Turn t;
    CHECK(!t.finish(false, false) && !t.wish());
    t.ask(true); CHECK(t.waiting() && t.wish() && t.finish(true, true) && !t.waiting() && !t.giveUp() && t.wish());       // in time
    t.ask(true); CHECK(t.giveUp() && !t.finish(true, true) && t.wish());                                                    // late
    t.ask(true); CHECK(t.finish(true, false) && !t.wish());                         // it could not: not again and again
    t.ask(true); CHECK(t.giveUp() && !t.finish(true, false) && !t.wish());
    // The worker has read the old wish when the new one comes: "already so" is no answer to it.
    t.ask(false); CHECK(t.finish(false, false));
    { const bool read = t.wish(); t.ask(true); CHECK(!t.finish(read, read) && t.waiting() && t.wish() && t.finish(true, true)); }
    // Given up on the way down, then asked to come back: the end of the way down answers nobody, and the wish to come back stays.
    t.ask(true); CHECK(t.giveUp()); t.ask(false); CHECK(!t.finish(true, true) && t.waiting() && !t.wish() && t.finish(false, false));
    unsigned late = 0;
    for (unsigned round = 0; round < 20000; ++round) {
        const bool wish = round & 1;
        t.ask(wish), a.begin();
        std::atomic<unsigned> ended{0};
        std::atomic<bool> go{false};
        std::thread radio([&] { while (!go) {} if (!t.finish(wish, wish) && a.back()) ++ended; });
        go = true;
        for (unsigned n = 0; n < round % 97 && t.waiting(); ++n) {}
        if (t.giveUp()) ++late, a.another();
        if (a.back()) ++ended;
        radio.join();
        CHECK(ended >= 1 && !a.back());                         // ended, and nobody is left behind
    }
    std::printf("away: good, late %s\n", late ? "at times" : "never");
}
