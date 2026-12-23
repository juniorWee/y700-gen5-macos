// SPDX-License-Identifier: BSD-2-Clause-Patent
// Runs NativeKeyStoreSecureToken.h for test_securetoken.py: one command per line in, one answer per line out. Bytes are hex, "-" is empty.
#include "NativeKeyStoreSecureToken.h"
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
namespace st = unixnu::secure_token;
using Bytes = std::vector<uint8_t>;

static Bytes unhex(const std::string &s) {
    Bytes b;
    if (s != "-") for (size_t i = 0; i + 1 < s.size(); i += 2) b.push_back((uint8_t)strtoul(s.substr(i, 2).c_str(), nullptr, 16));
    return b;
}
static std::string hex(const uint8_t *p, size_t n) {
    static const char digit[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) { s += digit[p[i] >> 4]; s += digit[p[i] & 15]; }
    return n ? s : "-";
}
static bool g_random = true;
static uint32_t g_acmAnswer = 0;
static std::string g_acm = "-";
static bool randomBytes(uint8_t *p, size_t n) { if (g_random) arc4random_buf(p, n); return g_random; }
static uint32_t acm(const uint8_t *handle, const uint8_t *user, const uint8_t *token, bool empty) {
    g_acm = hex(handle, 16) + hex(user, 16) + hex(token, 16) + (empty ? "01" : "00");
    return g_acmAnswer;
}
// An exact-size heap copy, so that the address sanitizer sees a read one byte past the input.
static std::unique_ptr<uint8_t[]> exact(const Bytes &b) {
    std::unique_ptr<uint8_t[]> p(new uint8_t[b.size() ? b.size() : 1]);
    if (!b.empty()) memcpy(p.get(), b.data(), b.size());
    return p;
}

int main() {
    Bytes key(32, 0);
    std::string line, op;
    while (std::getline(std::cin, line)) {
        std::istringstream in(line);
        in >> op;
        std::string a, b;
        if (op == "sha256" || op == "sha512") {
            in >> a;
            Bytes m = unhex(a);
            uint8_t d[64];
            // in two pieces, to cross the block buffer
            if (op == "sha256") { st::Sha256 h; h.update(m.data(), m.size() / 3); h.update(m.data() + m.size() / 3, m.size() - m.size() / 3); h.final(d); }
            else { st::Sha512 h; h.update(m.data(), m.size() / 3); h.update(m.data() + m.size() / 3, m.size() - m.size() / 3); h.final(d); }
            std::cout << hex(d, op == "sha256" ? 32 : 64) << "\n";
        } else if (op == "hmac256") {
            in >> a >> b;
            Bytes k = unhex(a), m = unhex(b);
            uint8_t d[32];
            st::Hmac<st::Sha256> h(k.data(), k.size());
            h.update(m.data(), m.size());
            h.final(d);
            std::cout << hex(d, 32) << "\n";
        } else if (op == "pbkdf2") {
            uint32_t rounds, n;
            in >> a >> b >> rounds >> n;
            Bytes pw = unhex(a), salt = unhex(b), out(n);
            st::pbkdf2Sha512(pw.data(), pw.size(), salt.data(), salt.size(), rounds, out.data(), n);
            std::cout << hex(out.data(), n) << "\n";
        } else if (op == "key") { in >> a; key = unhex(a); std::cout << "ok\n";
        } else if (op == "random") { in >> g_random; std::cout << "ok\n";
        } else if (op == "acm") { in >> std::hex >> g_acmAnswer; std::cout << "ok\n";
        } else if (op == "caps") {
            bool r, f, d;
            in >> r >> f >> d;
            std::cout << st::capsFor(r, f, d) << "\n";
        } else if (op == "check") {     // check selector caps outCount scalars...
            uint32_t sel, caps, outs, at = 0;
            in >> std::dec >> sel >> caps >> outs;
            std::vector<uint64_t> s;
            for (uint64_t v; in >> v;) s.push_back(v);
            std::cout << std::hex << st::checkCall(sel, caps, s.data(), (uint32_t)s.size(), outs, at) << " " << at << std::dec << "\n";
        } else if (op == "run") {       // run selector scalar0 scalar1 der -> rc output size acm
            uint32_t sel;
            uint64_t s[4] = {}, size = 0;
            in >> std::dec >> sel >> s[0] >> s[1] >> a;
            Bytes der = unhex(a);
            auto copy = exact(der);
            g_acm = "-";
            st::Output out;
            const st::Platform on = {key.data(), randomBytes, acm};
            const uint32_t rc = st::runCall(on, sel, s, copy.get(), der.size(), out, &size);
            std::cout << std::hex << rc << std::dec << " " << hex(out.b, out.n) << " " << size << " " << g_acm << "\n";
        } else if (op == "scrd") {
            in >> a;
            Bytes m = unhex(a);     // handle, user, token, empty
            uint8_t cmd[st::kAcmCommandBytes], who[st::kAcmContextBytes];
            st::encodePasscodeValidated(cmd, m.data(), m.data() + 16, m.data() + 32, m[48]);
            st::encodeAcmCaller(who, st::kAcmAddCredential);
            std::cout << hex(cmd, sizeof cmd) << " " << hex(who, sizeof who) << "\n";
        } else if (op == "noise") {     // random bytes, and random but well formed sequences, on every selector: none may succeed except a size call
            uint32_t rounds;
            in >> std::dec >> rounds;
            static const uint32_t sels[] = {74, 75, 76, 77, 78, 84, 85};
            unsigned good = 0;
            const st::Platform on = {key.data(), randomBytes, acm};
            for (uint32_t i = 0; i < rounds; ++i) {
                Bytes m;
                if (i & 1) {
                    m.resize(arc4random_uniform(300));
                    arc4random_buf(m.data(), m.size());
                    if (m.size() > 2 && i & 2) { m[0] = 0x30; m[1] = 0x82; }
                } else {
                    Bytes body;
                    for (unsigned k = arc4random_uniform(7); k; --k) {
                        static const uint8_t sizes[] = {0, 1, 15, 16, 17, 24, 25, 127};
                        const uint8_t n = sizes[arc4random_uniform(8)];
                        body.push_back(0x04); body.push_back(n);
                        for (unsigned j = 0; j < n; ++j) body.push_back(j < 12 ? 0 : (uint8_t)arc4random());
                    }
                    m.push_back(0x30);
                    if (body.size() >= 256) { m.push_back(0x82); m.push_back((uint8_t)(body.size() >> 8)); m.push_back((uint8_t)body.size()); }
                    else if (body.size() >= 128) { m.push_back(0x81); m.push_back((uint8_t)body.size()); }
                    else m.push_back((uint8_t)body.size());
                    m.insert(m.end(), body.begin(), body.end());
                }
                auto copy = exact(m);
                const uint32_t sel = sels[arc4random_uniform(7)];
                if (sel == 76) continue;    // a new verifier needs no secret: any password and UUID are good, and the KDF is slow
                uint64_t s[4] = {arc4random_uniform(20), 0, 0, 0}, size = 0;
                st::Output out;
                const uint32_t rc = st::runCall(on, sel, s, copy.get(), m.size(), out, &size);
                if (rc == st::kSuccess && sel != 78) {
                    // Allowed: a new unbound token (no password, no verifier), 6 bytes of DER around 128. Anything else is a hole.
                    if (sel == 74 && out.n == 134 && st::le32(out.b + 6 + 8) == st::kFlagUnbound) continue;
                    fprintf(stderr, "noise: selector %u succeeded with %zu bytes\n", sel, out.n);
                    ++good;
                }
                if (rc != st::kSuccess && out.n) ++good;
            }
            std::cout << good << "\n";
        } else { std::cout << "?\n"; }
        std::cout.flush();
    }
}
