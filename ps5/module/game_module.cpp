/*
 * PS5MKWii: loads game.elf, the player's own translated game, into the app (game_module.h).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A small ELF loader. The way in (executable memory from the console's direct memory, imports bound to the app's own functions
 * before anything runs, the game's unwind tables given to the app's unwinder) is learned from mihawk-99's PS5_RetroArch
 * (src/core_loader_ps5.cpp, GPL-3.0), which loads its cores so. The same code runs on the build machine
 * (scripts/split_rehearsal.sh), on x86-64 or arm64.
 *
 * The file comes from the player's own build, yet nothing in it is believed until it is checked: a damaged or half-copied one
 * must end in a message, not a crash.
 */
#include "game_module.h"

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <vector>

#ifdef __PROSPERO__
#include <ps5platform/exec.h>
extern "C" void __unw_add_dynamic_eh_frame_section(uintptr_t eh_frame_start);
#else
extern "C" void __register_frame(void *eh_frame);
#endif

namespace
{
constexpr uint64_t kPage = 0x4000, kLargest = uint64_t{1} << 30;
#if defined(__x86_64__)
constexpr unsigned kMachine = EM_X86_64, kRelative = 8, kAbsolute = 1, kGlobal = 6, kJump = 7;
#elif defined(__aarch64__)
constexpr unsigned kMachine = EM_AARCH64, kRelative = 1027, kAbsolute = 257, kGlobal = 1025, kJump = 1026;
#endif

char g_why[512];

__attribute__((format(printf, 1, 2))) const char *why(const char *format, ...)
{
    va_list values;
    va_start(values, format);
    vsnprintf(g_why, sizeof(g_why), format, values);
    va_end(values);
    return g_why;
}

struct Loader
{
    int fd = -1;
    unsigned char *base = nullptr; // where the game's address 0 is
    uint64_t span = 0;
    std::vector<Elf64_Phdr> segments;

    ~Loader()
    {
        if (fd >= 0)
            close(fd);
    }

    bool read_at(uint64_t offset, void *to, uint64_t size) const
    {
        for (uint64_t done = 0; done < size;)
        {
            const ssize_t n = pread(fd, static_cast<char *>(to) + done, std::min<uint64_t>(size - done, 4 << 20), off_t(offset + done));
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                return false;
            done += uint64_t(n);
        }
        return true;
    }

    // The checksum scripts/module_seal.py ends the file with: CRC-32, as zlib has it, eight bytes at a time.
    bool whole(uint64_t length) const
    {
        char seal[12];
        if (length <= sizeof(seal) || !read_at(length - sizeof(seal), seal, sizeof(seal)) || memcmp(seal, "PS5MKWii", 8) != 0)
            return false;
        length -= sizeof(seal);
        std::vector<uint32_t> table(8 * 256);
        for (uint32_t i = 0; i < 256; ++i)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
            table[i] = c;
        }
        for (uint32_t i = 256; i < 8 * 256; ++i)
            table[i] = (table[i - 256] >> 8) ^ table[table[i - 256] & 0xff];
        std::vector<unsigned char> part(4 << 20);
        uint32_t crc = ~0u;
        for (uint64_t at = 0; at < length;)
        {
            const uint64_t size = std::min<uint64_t>(length - at, part.size());
            if (!read_at(at, part.data(), size))
                return false;
            uint64_t i = 0;
            for (; i + 8 <= size; i += 8)
            {
                uint32_t low, high;
                memcpy(&low, &part[i], 4);
                memcpy(&high, &part[i + 4], 4);
                low ^= crc;
                crc = table[7 * 256 + (low & 0xff)] ^ table[6 * 256 + (low >> 8 & 0xff)] ^ table[5 * 256 + (low >> 16 & 0xff)] ^ table[4 * 256 + (low >> 24)] ^
                      table[3 * 256 + (high & 0xff)] ^ table[2 * 256 + (high >> 8 & 0xff)] ^ table[256 + (high >> 16 & 0xff)] ^ table[high >> 24];
            }
            for (; i < size; ++i)
                crc = (crc >> 8) ^ table[(crc ^ part[i]) & 0xff];
            at += size;
        }
        uint32_t stored;
        memcpy(&stored, seal + 8, 4);
        return stored == ~crc;
    }

    // [address, address + size) inside one of the game's segments
    bool inside(uint64_t address, uint64_t size, unsigned flags = 0) const
    {
        for (const auto &s : segments)
            if (s.p_type == PT_LOAD && (s.p_flags & flags) == flags && address >= s.p_vaddr && size <= s.p_memsz &&
                address - s.p_vaddr <= s.p_memsz - size)
                return true;
        return false;
    }

    template <typename T> const T *table(uint64_t address, uint64_t count) const
    {
        return address % alignof(T) == 0 && count <= kLargest / sizeof(T) && inside(address, count * sizeof(T))
                   ? reinterpret_cast<const T *>(base + address)
                   : nullptr;
    }
};

bool reserve(Loader &l, void **region_out)
{
#ifdef __PROSPERO__
    static ps5_exec_region region; // for as long as the app runs
    ps5_exec_request request{};
    request.bytes = l.span;
    request.flags = PS5_EXEC_TOGGLED;
    if (ps5_exec_alloc(&request, &region) != 0)
        return false;
    l.base = static_cast<unsigned char *>(region.base);
    memset(l.base, 0, l.span); // direct memory holds what it last held
    *region_out = &region;
#else
    void *p = mmap(nullptr, l.span + kPage, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
        return false;
    l.base = reinterpret_cast<unsigned char *>((reinterpret_cast<uintptr_t>(p) + kPage - 1) & ~(kPage - 1));
    *region_out = nullptr;
#endif
    return true;
}

bool make_executable(Loader &l, void *region, uint64_t offset, uint64_t size)
{
#ifdef __PROSPERO__
    (void)l;
    return ps5_exec_protect(static_cast<ps5_exec_region *>(region), offset, size, false) == 0;
#else
    (void)region;
    __builtin___clear_cache(reinterpret_cast<char *>(l.base + offset), reinterpret_cast<char *>(l.base + offset + size));
    return mprotect(l.base + offset, size, PROT_READ | PROT_EXEC) == 0;
#endif
}

void *find_export(const char *name)
{
    const auto *end = ps5mkwii_exports + ps5mkwii_export_count; // sorted by scripts/module_exports.py
    const auto *at = std::lower_bound(ps5mkwii_exports, end, name, [](const ps5mkwii_export &e, const char *n) { return strcmp(e.name, n) < 0; });
    return at != end && strcmp(at->name, name) == 0 ? at->address : nullptr;
}
} // namespace

extern "C" const char *ps5mkwii_load_game(const char *path, const ps5mkwii_game **game)
{
    Loader l;
    l.fd = open(path, O_RDONLY | O_CLOEXEC);
    if (l.fd < 0)
        return errno == ENOENT ? why("there is no %s", path) : why("%s cannot be opened (error %d)", path, errno);
    const off_t length = lseek(l.fd, 0, SEEK_END);
    Elf64_Ehdr h;
    if (length < off_t(sizeof(h)) || uint64_t(length) > kLargest || !l.read_at(0, &h, sizeof(h)) || memcmp(h.e_ident, ELFMAG, SELFMAG) != 0 ||
        h.e_ident[EI_CLASS] != ELFCLASS64 || h.e_type != ET_DYN || h.e_machine != kMachine || h.e_phentsize != sizeof(Elf64_Phdr) ||
        h.e_phnum == 0 || h.e_phnum > 32)
        return why("%s is not a game built for this app", path);
    if (!l.whole(uint64_t(length)))
        return why("%s is damaged or was not copied whole: copy it again", path);
    l.segments.resize(h.e_phnum);
    if (!l.read_at(h.e_phoff, l.segments.data(), h.e_phnum * sizeof(Elf64_Phdr)))
        return why("%s is cut short: copy it again", path);

    const Elf64_Phdr *dynamic = nullptr, *frames = nullptr;
    uint64_t last_end = 0;
    for (const auto &s : l.segments)
    {
        if (s.p_type == PT_TLS)
            return why("%s was built with thread-local storage this app does not load", path);
        if (s.p_type == PT_DYNAMIC)
            dynamic = &s;
        if (s.p_type == PT_GNU_EH_FRAME)
            frames = &s;
        if (s.p_type != PT_LOAD || s.p_memsz == 0)
            continue;
        if (s.p_vaddr % kPage != 0 || s.p_filesz > s.p_memsz || s.p_memsz > kLargest || s.p_vaddr > kLargest || s.p_vaddr < last_end)
            return why("%s has a damaged layout: copy it again", path);
        if (s.p_offset > uint64_t(length) || s.p_filesz > uint64_t(length) - s.p_offset)
            return why("%s is cut short: copy it again", path);
        last_end = (s.p_vaddr + s.p_memsz + kPage - 1) & ~(kPage - 1);
    }
    l.span = last_end;
    if (dynamic == nullptr || l.span == 0)
        return why("%s is not a game built for this app", path);

    void *region = nullptr;
    if (!reserve(l, &region))
        return why("there is no memory for the game (%llu MB)", (unsigned long long)(l.span >> 20));
    for (const auto &s : l.segments)
        if (s.p_type == PT_LOAD && s.p_filesz != 0 && !l.read_at(s.p_offset, l.base + s.p_vaddr, s.p_filesz))
            return why("%s could not be read (error %d)", path, errno);

    uint64_t symbols_at = 0, strings_at = 0, strings_size = 0, rela_at = 0, rela_size = 0, jump_at = 0, jump_size = 0, init_at = 0, init_size = 0;
    const uint64_t entries = dynamic->p_memsz / sizeof(Elf64_Dyn);
    const auto *d = l.table<Elf64_Dyn>(dynamic->p_vaddr, entries);
    for (uint64_t i = 0; d != nullptr && i < entries && d[i].d_tag != DT_NULL; ++i)
        switch (const uint64_t v = d[i].d_un.d_val; d[i].d_tag)
        {
        case DT_SYMTAB: symbols_at = v; break;
        case DT_STRTAB: strings_at = v; break;
        case DT_STRSZ: strings_size = v; break;
        case DT_RELA: rela_at = v; break;
        case DT_RELASZ: rela_size = v; break;
        case DT_JMPREL: jump_at = v; break;
        case DT_PLTRELSZ: jump_size = v; break;
        case DT_INIT_ARRAY: init_at = v; break;
        case DT_INIT_ARRAYSZ: init_size = v; break;
        case DT_TEXTREL: return why("%s was linked wrongly (text relocations)", path);
        default: break;
        }
    const char *strings = strings_size != 0 ? l.table<char>(strings_at, strings_size) : nullptr;
    if (strings == nullptr || strings[strings_size - 1] != '\0' || symbols_at == 0)
        return why("%s is not a game built for this app", path);

    char missing[320] = "";
    unsigned missing_count = 0;
    const auto address_of = [&](uint64_t index, uint64_t &address) {
        const auto *s = l.table<Elf64_Sym>(symbols_at + index * sizeof(Elf64_Sym), 1);
        if (s == nullptr || s->st_name >= strings_size)
            return false;
        // Shared with the app (scripts/module_shared.txt) or missing from the game: the app's. Everything else is the game's own.
        if (void *ours = find_export(strings + s->st_name))
            address = reinterpret_cast<uint64_t>(ours);
        else if (s->st_shndx != SHN_UNDEF && l.inside(s->st_value, 1))
            address = reinterpret_cast<uint64_t>(l.base) + s->st_value;
        else if (ELF64_ST_BIND(s->st_info) == STB_WEAK)
            address = 0;
        else
        {
            if (missing_count++ < 4)
                snprintf(missing + strlen(missing), sizeof(missing) - strlen(missing), " %.70s", strings + s->st_name);
            address = 0;
        }
        return true;
    };
    for (const auto &[at, size] : {std::pair{rela_at, rela_size}, std::pair{jump_at, jump_size}})
    {
        const auto *r = size != 0 ? l.table<Elf64_Rela>(at, size / sizeof(Elf64_Rela)) : nullptr;
        if (size != 0 && r == nullptr)
            return why("%s has a damaged layout: copy it again", path);
        for (uint64_t i = 0; i < size / sizeof(Elf64_Rela); ++i)
        {
            const unsigned type = unsigned(ELF64_R_TYPE(r[i].r_info));
            uint64_t value = reinterpret_cast<uint64_t>(l.base);
            if (type == 0)
                continue;
            if (!l.inside(r[i].r_offset, 8, PF_W) ||
                (type == kAbsolute || type == kGlobal || type == kJump ? !address_of(ELF64_R_SYM(r[i].r_info), value) : type != kRelative))
                return why("%s has a damaged layout: copy it again", path);
            value += uint64_t(r[i].r_addend);
            memcpy(l.base + r[i].r_offset, &value, sizeof(value));
        }
    }
    if (missing_count != 0)
        return why("the game was built for another version of this app: build it again (%u missing:%s)", missing_count, missing);

    const auto *init = init_size != 0 ? l.table<uint64_t>(init_at, init_size / 8) : nullptr;
    for (uint64_t i = 0; init != nullptr && i < init_size / 8; ++i)
        if (!l.inside(init[i] - reinterpret_cast<uint64_t>(l.base), 1, PF_X))
            return why("%s has a damaged layout: copy it again", path);

    for (const auto &s : l.segments)
        if (s.p_type == PT_LOAD && (s.p_flags & PF_X) != 0 && !make_executable(l, region, s.p_vaddr, (s.p_memsz + kPage - 1) & ~(kPage - 1)))
            return why("the console refused to run the game's code (error %d)", errno);

    // C++ exceptions pass through the game's functions: its tables start where .eh_frame_hdr says.
    if (frames != nullptr && frames->p_memsz >= 8 && l.inside(frames->p_vaddr, 8) && l.base[frames->p_vaddr + 1] == 0x1b /* pcrel, sdata4 */)
    {
        int32_t distance;
        memcpy(&distance, l.base + frames->p_vaddr + 4, sizeof(distance));
        const uint64_t at = frames->p_vaddr + 4 + uint64_t(int64_t{distance});
        if (!l.inside(at, 4))
            return why("%s has a damaged layout: copy it again", path);
#ifdef __PROSPERO__
        __unw_add_dynamic_eh_frame_section(reinterpret_cast<uintptr_t>(l.base + at));
#else
        __register_frame(l.base + at);
#endif
    }
    else
        return why("%s was linked without its unwind tables", path);

    // The game says what it is before any of its code but this one function runs.
    const ps5mkwii_game *info = nullptr;
    const uint64_t symbol_count = strings_at > symbols_at ? (strings_at - symbols_at) / sizeof(Elf64_Sym) : 0; // an upper bound
    for (uint64_t i = 1; i < symbol_count && info == nullptr; ++i)
    {
        const auto *s = l.table<Elf64_Sym>(symbols_at + i * sizeof(Elf64_Sym), 1);
        if (s != nullptr && s->st_shndx != SHN_UNDEF && s->st_name < strings_size && strcmp(strings + s->st_name, "ps5mkwii_game_info") == 0 &&
            l.inside(s->st_value, 1, PF_X))
            info = reinterpret_cast<const ps5mkwii_game *(*)()>(l.base + s->st_value)();
    }
    if (info == nullptr || info->magic != PS5MKWII_GAME_MAGIC || info->layout != PS5MKWII_GAME_LAYOUT || strcmp(info->build, PS5MKWII_BUILD_ID) != 0)
        return why("the game was built for another version of this app: build it again");
    *game = info;
    ps5mkwii_game_known(info); // its constructors may ask for the region
    for (uint64_t i = 0; i < init_size / 8; ++i)
        reinterpret_cast<void (*)()>(init[i])();
    return nullptr;
}
