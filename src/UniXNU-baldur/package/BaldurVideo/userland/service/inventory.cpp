// SPDX-License-Identifier: BSD-2-Clause-Patent
// Writes to stdout, as a binary property list, the decoder list the kernel's driver gives VideoToolbox (vt/Sm8750VideoVTHost.cpp), each entry with
// its codec's short name: [{Codec, Entry}]. build-service.py makes the plug-in's Info.plist from it. From yzddmr6/onepluspad-2pro-macos.
#include "Sm8750VideoVTContract.h"
#include <cstdio>

int main()
{
    using namespace sm8750video;
    vtwire::Plist p;
    int items[caps::kCodecCount];
    for (uint32_t i = 0; i < caps::kCodecCount; ++i) {
        const int keys[] = {p.string("Codec"), p.string("Entry")};
        const int values[] = {p.string(caps::kCodecs[i].shortName), vtcontract::inventoryEntry(p, caps::kCodecs[i])};
        items[i] = p.dict(keys, values, 2);
    }
    static uint8_t out[16384];
    const uint32_t size = p.write(p.array(items, caps::kCodecCount), out, sizeof out);
    return size && fwrite(out, 1, size, stdout) == size ? 0 : 1;
}
