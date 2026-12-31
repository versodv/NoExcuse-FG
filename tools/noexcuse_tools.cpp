// NoExcuse-FG consolidated local shader setup toolset (multi-call binary).
// Dispatches: noexcuse_tools.exe <subcommand> [args...]
// Built purely from public C++ sources in tools/ with zero proprietary dependencies.

#include <cstdio>
#include <cstring>
#include <vector>

extern int tool_extract_4k_shaders_main(int argc, char** argv);
extern int tool_transpile_fp8_island_main(int argc, char** argv);
extern int tool_gen_rdna3_fasternet_main(int argc, char** argv);
extern int tool_pack_island_main(int argc, char** argv);
extern int tool_transpile_rdna2_swm_main(int argc, char** argv);
extern int tool_patch_rdna2_fast_swm_main(int argc, char** argv);
extern int tool_gen_rdna2_conv_main(int argc, char** argv);
extern int tool_gen_rdna2_fasternet_main(int argc, char** argv);
extern int tool_pack_rdna2_main(int argc, char** argv);
extern int tool_gen_intel_xmx_main(int argc, char** argv);
extern int tool_pack_intel_xmx_main(int argc, char** argv);

struct ToolEntry {
    const char* name;
    int (*fn)(int, char**);
};

static const ToolEntry kTools[] = {
    {"extract_4k_shaders",   tool_extract_4k_shaders_main},
    {"transpile_fp8_island", tool_transpile_fp8_island_main},
    {"gen_rdna3_fasternet",  tool_gen_rdna3_fasternet_main},
    {"pack_island",          tool_pack_island_main},
    {"transpile_rdna2_swm",  tool_transpile_rdna2_swm_main},
    {"patch_rdna2_fast_swm", tool_patch_rdna2_fast_swm_main},
    {"gen_rdna2_conv",       tool_gen_rdna2_conv_main},
    {"gen_rdna2_fasternet",  tool_gen_rdna2_fasternet_main},
    {"pack_rdna2",           tool_pack_rdna2_main},
    {"gen_intel_xmx",        tool_gen_intel_xmx_main},
    {"pack_intel_xmx",       tool_pack_intel_xmx_main},
};

static void print_usage(FILE* out) {
    std::fprintf(out, "Usage: noexcuse_tools.exe <subcommand> [args...]\n");
    std::fprintf(out, "Subcommands:\n");
    for (const auto& t : kTools) {
        std::fprintf(out, "  %s\n", t.name);
    }
}

int main(int argc, char** argv) {
    if (argc < 2 || std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0) {
        print_usage(argc < 2 ? stderr : stdout);
        return argc < 2 ? 1 : 0;
    }
    if (std::strcmp(argv[1], "--list") == 0) {
        for (const auto& t : kTools) {
            std::printf("%s\n", t.name);
        }
        return 0;
    }

    const char* cmd = argv[1];
    for (const auto& t : kTools) {
        if (std::strcmp(cmd, t.name) == 0) {
            std::vector<char*> sub_argv;
            sub_argv.reserve(static_cast<size_t>(argc));
            for (int i = 1; i < argc; ++i) {
                sub_argv.push_back(argv[i]);
            }
            sub_argv.push_back(nullptr);
            return t.fn(argc - 1, sub_argv.data());
        }
    }

    std::fprintf(stderr, "Error: unknown subcommand '%s'\n", cmd);
    print_usage(stderr);
    return 1;
}
