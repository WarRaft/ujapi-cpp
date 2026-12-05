// Vulkan's shaders as HLSL files (tools/spirv.sh compiles them to SPIR-V):
// the generic fixed-function pipeline's (smooth and flat) and the ambient
// occlusion's, from src/d3d11/hlsl.cpp, each resource given its Vulkan
// binding (src/vk/vk.cpp's descriptor set layouts).
//
//   spirv <folder>
#include "../src/d3d11/hlsl.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>
#include <string>

namespace {

using Bindings = std::map<std::string, std::pair<int, int>>;

// Set 0: what a pass binds once; set 1: a draw's textures and samplers.
const Bindings FFP = {
    {"b0", {0, 0}}, {"b1", {1, 0}}, {"b2", {2, 0}}, {"t4", {3, 0}}, {"s4", {4, 0}}, {"t5", {5, 0}}, {"s5", {6, 0}}, {"t6", {7, 0}},
    {"t7", {8, 0}}, {"s7", {9, 0}}, {"t8", {10, 0}}, {"s8", {11, 0}}, {"t0", {0, 1}}, {"s0", {1, 1}}, {"t1", {2, 1}}, {"s1", {3, 1}},
    {"t2", {4, 1}}, {"s2", {5, 1}}, {"t3", {6, 1}}, {"s3", {7, 1}},
};
const Bindings AO = {{"b0", {0, 0}}, {"t0", {1, 0}}, {"t1", {2, 0}}};

// Each declaration with a register(x) given [[vk::binding(binding, set)]].
std::string vk_bound(const std::string &src, const Bindings &b) {
    std::istringstream in(src);
    std::string line, out;
    while (std::getline(in, line)) {
        size_t r = line.find(": register(");
        if (r != std::string::npos) {
            std::string reg = line.substr(r + 11, line.find(')', r) - r - 11);
            auto it = b.find(reg);
            if (it == b.end()) {
                std::fprintf(stderr, "spirv: no binding for register(%s)\n", reg.c_str());
                std::exit(1);
            }
            size_t ind = line.find_first_not_of(' ');
            line = line.substr(0, ind) + "[[vk::binding(" + std::to_string(it->second.first) + ", " + std::to_string(it->second.second) + ")]] " +
                   line.substr(ind);
        }
        out += line + "\n";
    }
    return out;
}

void write(const std::string &dir, const char *name, const std::string &text) {
    std::string path = dir + "/" + name;
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) {
        std::perror(path.c_str());
        std::exit(1);
    }
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 2) {
        std::fprintf(stderr, "spirv <folder>\n");
        return 1;
    }
    std::string dir = argv[1];
    write(dir, "ffp.hlsl", vk_bound(ujapi::d11::ffp_hlsl(nullptr, false), FFP));
    write(dir, "ffp_flat.hlsl", vk_bound(ujapi::d11::ffp_hlsl(nullptr, true), FFP));
    write(dir, "ao.hlsl", vk_bound(ujapi::d11::AO_HLSL, AO));
    return 0;
}
