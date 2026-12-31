// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>
#include <string>

namespace {

static bool isSafeIdentChar(unsigned char c) {
    return std::isalnum(c) != 0 || c == '_';
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <official_amd_fg_402.dll> <out_dxbc_dir>\n", argv[0]);
        return 1;
    }
    std::string dllPath = argv[1];
    std::string outDir = argv[2];
    if (!outDir.empty() && outDir.back() != '\\' && outDir.back() != '/') outDir.push_back('/');
    std::ifstream f(dllPath, std::ios::binary);
    if (!f) { fprintf(stderr, "Failed to open %s\n", dllPath.c_str()); return 1; }
    std::vector<uint8_t> dll((std::istreambuf_iterator<char>(f)), {});
    if (dll.empty()) { fprintf(stderr, "Input file is empty: %s\n", dllPath.c_str()); return 1; }

    int cnt = 0;
    for (size_t i = 0; i + 32 < dll.size(); i += 4) {
        if (dll[i]=='D' && dll[i+1]=='X' && dll[i+2]=='B' && dll[i+3]=='C') {
            uint32_t sz = 0, ch = 0;
            memcpy(&sz, &dll[i+24], 4); memcpy(&ch, &dll[i+28], 4);
            if (sz > 64 && sz < 20000000 && ch >= 1 && ch <= 32 && i + sz <= dll.size()) {
                const char* base = (const char*)&dll[i];
                std::string name;
                for (size_t k = 0; k + 12 < sz; ++k) {
                    if (memcmp(base + k, "mlfi_4k_", 8) == 0) {
                        size_t e = k;
                        while (e < sz && isSafeIdentChar((unsigned char)base[e])) ++e;
                        if (e > k + 8) name.assign(base + k, e - k);
                        break;
                    }
                }
                if (!name.empty()) {
                    std::string out = outDir + name + ".dxbc";
                    std::ofstream o(out, std::ios::binary);
                    if (!o) {
                        fprintf(stderr, "Failed to open output file %s (does output directory exist?)\n", out.c_str());
                        return 1;
                    }
                    o.write((const char*)&dll[i], sz);
                    if (!o.good()) {
                        fprintf(stderr, "Failed to write %s\n", out.c_str());
                        return 1;
                    }
                    cnt++;
                }
                size_t alignedSz = ((size_t)sz + 3u) & ~size_t(3u);
                if (alignedSz >= 4u) i += alignedSz - 4u;
            }
        }
    }
    printf("Extracted %d mlfi_4k_* shaders\n", cnt);
    return (cnt > 0) ? 0 : 1;
}
