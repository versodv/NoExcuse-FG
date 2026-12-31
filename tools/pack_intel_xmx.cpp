// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
// Packs pure-SPIR-V Intel Arc XMX (VK_KHR_cooperative_matrix) shaders into intel_xmx_shaders.bin
// ('IXMX' = 0x584D5849, LZNT1 / RAW — 100% compatible with wrapper.cpp loadExternalShaderPack).

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#endif
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>
#include <string>
#include <algorithm>

namespace {

#ifdef _WIN32
typedef LONG (NTAPI *PFN_RtlGetCompressionWorkSpaceSize)(USHORT, PULONG, PULONG);
typedef LONG (NTAPI *PFN_RtlCompressBuffer)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG, ULONG, PULONG, PVOID);

static constexpr uint16_t FMT_LZNT1_MAX = 0x0002 | 0x0100;
#endif
static constexpr uint32_t PACK_MAGIC_IXMX = 0x584D5849u; // 'IXMX'

#pragma pack(push, 1)
struct PackEntry {
    uint32_t passId; // (tileVariant << 16) | passNumber
    uint32_t offset;
    uint32_t size;
};
struct PackHeader {
    uint32_t magic;
    uint32_t count;
    uint32_t rawSize;
    uint32_t compSize;
};
#pragma pack(pop)

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <spv_dir> <out_intel_xmx_shaders.bin>\n", argv[0]);
        return 1;
    }
    std::string spvDir = argv[1];
    std::string outPath = argv[2];
    if (!spvDir.empty() && spvDir.back() != '\\' && spvDir.back() != '/') spvDir.push_back('/');

    // Scan spv_dir for files named: xmx_t<tile>_p<pass>.spv
    struct Item { uint32_t key; std::string path; };
    std::vector<Item> items;
#ifdef _WIN32
    std::string pattern = spvDir + "xmx_t*_p*.spv";
    WIN32_FIND_DATAA fd{};
    HANDLE hf = FindFirstFileA(pattern.c_str(), &fd);
    if (hf == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "No SPIR-V files found matching %s\n", pattern.c_str());
        return 1;
    }
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        int tv = -1, pid = -1;
        if (sscanf(fd.cFileName, "xmx_t%d_p%d.spv", &tv, &pid) == 2 && tv >= 0 && tv <= 3 && pid >= 0 && pid <= 190) {
            uint32_t key = ((uint32_t)tv << 16u) | ((uint32_t)pid & 0xFFFFu);
            items.push_back({key, spvDir + fd.cFileName});
        }
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
#else
    DIR* dir = opendir(spvDir.c_str());
    if (!dir) {
        fprintf(stderr, "Failed to open directory %s\n", spvDir.c_str());
        return 1;
    }
    while (struct dirent* ent = readdir(dir)) {
        int tv = -1, pid = -1;
        if (sscanf(ent->d_name, "xmx_t%d_p%d.spv", &tv, &pid) == 2 && tv >= 0 && tv <= 3 && pid >= 0 && pid <= 190) {
            uint32_t key = ((uint32_t)tv << 16u) | ((uint32_t)pid & 0xFFFFu);
            items.push_back({key, spvDir + ent->d_name});
        }
    }
    closedir(dir);
#endif

    if (items.empty()) {
        fprintf(stderr, "No valid xmx_t<tile>_p<pass>.spv files found in %s\n", spvDir.c_str());
        return 1;
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.key < b.key; });

    std::vector<PackEntry> entries;
    std::vector<uint8_t> payload;
    for (const auto& it : items) {
        std::ifstream f(it.path, std::ios::binary);
        if (!f) { fprintf(stderr, "Failed to open %s\n", it.path.c_str()); return 1; }
        std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), {});
        if (d.size() < 20 || (d.size() & 3u) != 0u) {
            fprintf(stderr, "Invalid SPIR-V size (%zu B) in %s\n", d.size(), it.path.c_str());
            return 1;
        }
        uint32_t spvMagic = 0;
        memcpy(&spvMagic, d.data(), 4);
        if (spvMagic != 0x07230203u) {
            fprintf(stderr, "Invalid SPIR-V magic 0x%08X in %s\n", spvMagic, it.path.c_str());
            return 1;
        }
        PackEntry e{ it.key, (uint32_t)payload.size(), (uint32_t)d.size() };
        entries.push_back(e);
        payload.insert(payload.end(), d.begin(), d.end());
    }

    std::vector<uint8_t> raw;
    size_t entBytes = entries.size() * sizeof(PackEntry);
    raw.resize(entBytes + payload.size());
    memcpy(raw.data(), entries.data(), entBytes);
    memcpy(raw.data() + entBytes, payload.data(), payload.size());

    std::vector<uint8_t> comp;
    bool compressed = false;
#ifdef _WIN32 // other systems store the pack uncompressed
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (ntdll) {
        auto pWork = (PFN_RtlGetCompressionWorkSpaceSize)GetProcAddress(ntdll, "RtlGetCompressionWorkSpaceSize");
        auto pComp = (PFN_RtlCompressBuffer)GetProcAddress(ntdll, "RtlCompressBuffer");
        if (pWork && pComp) {
            ULONG wsComp = 0, wsFrag = 0;
            if (pWork(FMT_LZNT1_MAX, &wsComp, &wsFrag) == 0 && wsComp > 0) {
                std::vector<uint8_t> ws(wsComp);
                comp.resize(raw.size() + 65536);
                ULONG finalComp = 0;
                LONG st = pComp(FMT_LZNT1_MAX, raw.data(), (ULONG)raw.size(),
                                comp.data(), (ULONG)comp.size(), 4096, &finalComp, ws.data());
                if (st == 0 && finalComp > 0 && finalComp < raw.size()) {
                    comp.resize(finalComp);
                    compressed = true;
                }
            }
        }
    }
#endif
    if (!compressed) comp = raw;

    PackHeader hdr{ PACK_MAGIC_IXMX, (uint32_t)entries.size(), (uint32_t)raw.size(), (uint32_t)comp.size() };
    std::ofstream of(outPath, std::ios::binary);
    if (!of) { fprintf(stderr, "Failed to write %s\n", outPath.c_str()); return 1; }
    of.write((const char*)&hdr, sizeof(hdr));
    of.write((const char*)comp.data(), comp.size());
    if (!of.good()) { fprintf(stderr, "Write error on %s\n", outPath.c_str()); return 1; }

    printf("Packed %u Intel Arc XMX SPIR-V shaders (%s): raw=%u B -> stored=%u B (%.2fx ratio)\n",
           hdr.count, compressed ? "LZNT1" : "RAW", hdr.rawSize, hdr.compSize,
           double(hdr.rawSize) / double(hdr.compSize));
    return 0;
}
