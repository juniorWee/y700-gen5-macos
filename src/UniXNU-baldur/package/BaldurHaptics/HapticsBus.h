// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// The two motor chips' I2C bus (i2c@a98000: QUP wrapper 1, serial engine 6) and their reset pins. One thread at a time, except quiet().
namespace baldur_haptics {

class HapticsBus {
public:
    enum Motor : unsigned {Right, Left, Motors};        // 0x5a, 0x5b: Android's names "_l" and "_r" are swapped on this tablet
    static constexpr uint8_t kAddress[Motors] = {0x5a, 0x5b};

    int open(bool change);                              // maps and looks; `change`: also sets the pins that Android sets
    bool awake(unsigned motor) const;                   // its reset line is high
    void restart(unsigned motor);                       // 2 ms in reset, then running
    void quiet(unsigned motor);                         // into reset, whatever it is doing: one register write, from any thread, any time
    int write(uint8_t address, const uint8_t *bytes, unsigned n);
    int read(uint8_t address, uint8_t reg, uint8_t *bytes, unsigned n);
    void wait(unsigned us);

private:
    int transfer(uint8_t address, const uint8_t *out, unsigned outBytes, uint8_t *in, unsigned inBytes);
};

}  // namespace baldur_haptics
