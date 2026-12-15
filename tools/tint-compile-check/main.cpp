/*
 * PS5MKWii: check ps5/tint_compile on the build machine against the Tint command-line tool.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Usage: tint-compile-check <wgsl dir> <spv dir>
 * For each <name>.wgsl, compiles vs_main and fs_main with mkw::tint_compile and compares the words with
 * <spv dir>/<name>.vert.spv and .frag.spv from the CLI. Exit 0 only if every one matches exactly.
 */
#include "tint_compile.hpp"

#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace
{
std::string read_text(const std::string &path)
{
    std::ifstream f(path);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

std::vector<uint32_t> read_words(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::vector<uint32_t> words(bytes.size() / 4);
    std::memcpy(words.data(), bytes.data(), words.size() * 4);
    return words;
}
} // namespace

int main(int argc, char **argv)
{
    if (argc != 3)
    {
        std::fprintf(stderr, "usage: tint-compile-check <wgsl dir> <spv dir>\n");
        return 2;
    }
    mkw::tint_compile::initialize();
    const std::string wgsl_dir = argv[1], spv_dir = argv[2];
    DIR *d = opendir(wgsl_dir.c_str());
    if (d == nullptr)
        return 2;
    unsigned checked = 0, matched = 0;
    while (dirent *e = readdir(d))
    {
        std::string name = e->d_name;
        if (name.size() < 6 || name.substr(name.size() - 5) != ".wgsl")
            continue;
        name.resize(name.size() - 5);
        const std::string wgsl = read_text(wgsl_dir + "/" + name + ".wgsl");
        for (const auto &[ep, stage] : {std::pair{"vs_main", "vert"}, std::pair{"fs_main", "frag"}})
        {
            std::vector<uint32_t> ours;
            std::string error;
            ++checked;
            if (!mkw::tint_compile::wgsl_to_spirv(wgsl, ep, ours, error))
            {
                std::printf("FAIL %s %s: %s\n", name.c_str(), ep, error.c_str());
                continue;
            }
            const auto cli = read_words(spv_dir + "/" + name + "." + stage + ".spv");
            const bool same = ours == cli;
            matched += same;
            std::printf("%s %s %s: %zu words, %s the CLI's\n", same ? "PASS" : "FAIL", name.c_str(), ep, ours.size(),
                        same ? "identical to" : "different from");
        }
    }
    closedir(d);
    std::printf("%u of %u entry points identical to the Tint CLI\n", matched, checked);
    return matched == checked && checked > 0 ? 0 : 1;
}
