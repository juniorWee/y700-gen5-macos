// SPDX-License-Identifier: MIT
// Run on the test driver's own tiny modules and Metal libraries.
#include "air_to_nir/bitcode_reader.hpp"
#include "air_to_nir/mtlb_parser.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <vector>

using namespace nm::air;
// Debug tables can add module-level constants, shifting all local IDs.
// Compare the instructions and arguments by their position in the function,
// and constants by their contents. Never erase the distinction between IDs.
static bool value(const AirModule& m, const AirFunction& f, uint32_t id, int depth = 0) {
    const auto* ref = m.lookup_value(&f,id);
    if (!ref || depth > 8) return false;
    std::cout << ' ' << int(ref->kind) << ':' << ref->type_id << ':';
    if (const auto* c = m.lookup_constant(&f,id)) {
        std::cout << '[' << c->int_val << ':' << c->opcode;
        for (auto d : c->data) std::cout << ',' << d;
        for (auto v : c->elems) if (!value(m,f,v,depth+1)) return false;
        std::cout << ']';
    } else if (id >= f.local_value_base) {
        std::cout << 'L' << (id - f.local_value_base);
    } else {
        std::cout << 'G' << id;
    }
    return true;
}
static bool describe(const uint8_t* p, size_t n, const std::string& entry, AirStage stage) {
    AirModule m;
    std::string error;
    if (!parse_air_bitcode(p, n, m, error) || !parse_air_metadata(m, error)) {
        std::cerr << entry << " " << error << "\n";
        return false;
    }
    if (stage != AirStage::Unknown) {
        bool found = false;
        for (const auto& e : m.entries) {
            if (e.func_name != entry || e.stage != stage) continue;
            found = true;
            std::cout << entry << " stage " << int(e.stage) << " inputs " << e.inputs.size()
                      << " outputs " << e.outputs.size() << "\n";
        }
        if (!found) {
            std::cerr << "entry metadata missing for " << entry << "\n";
            return false;
        }
    }
    unsigned functions = 0, stores = 0;
    for (const auto &f : m.functions) {
        if (f.is_declaration) continue;
        ++functions;
        std::cout << "fn " << f.name << " args " << f.arg_value_ids.size() << " blocks " << f.blocks.size() << "\n";
        for (const auto& b : f.blocks) for (const auto& i : b.insts) {
            std::cout << b.index << " " << int(i.kind) << " id " << (i.value_id ? i.value_id - f.local_value_base + 1 : 0) << " type " << i.type_id
                      << " op " << i.opcode << " flags " << i.flags;
            if (i.kind == InstKind::Store) {
                ++stores;
                std::cout << " store align " << i.alignment << " volatile " << i.is_volatile;
            }
            std::cout << " uses";
            for (auto v : i.operands) if (!value(m,f,v)) return false;
            for (auto index : i.indices) std::cout << " index " << index;
            std::cout << "\n";
        }
    }
    return functions && ((stage != AirStage::Compute && stage != AirStage::Unknown) || stores == 1);
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::ifstream in(argv[1],std::ios::binary);
    std::vector<uint8_t> v{std::istreambuf_iterator<char>(in), {}};
    if (v.size() < 4) return 2;
    if (v[0] != 'M') return describe(v.data(),v.size(),"",AirStage::Unknown) ? 0 : 1;
    MtlbArchive lib;
    std::string error;
    if (!parse_mtlb(v.data(), v.size(), true, lib, error)) {
        std::cerr << error << "\n";
        return 1;
    }
    const std::map<std::string, AirStage> expected = {
        {"sample_position", AirStage::Vertex}, {"sample_color", AirStage::Fragment}, {"weighted_pair", AirStage::Compute}
    };
    bool ok = lib.functions.size() == expected.size();
    for (const auto &item : expected) {
        const auto* f = lib.find_function(item.first);
        if (!f || !f->has_bitcode || !describe(f->bitcode_ptr, f->bitcode_size, item.first, item.second)) ok = false;
    }
    return ok ? 0 : 1;
}
