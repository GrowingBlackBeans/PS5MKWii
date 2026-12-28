/*
 * PS5MKWii: where WiiCompiled's product keeps its files on the console.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The runtime puts its Config.toml, logs, caches and NAND under $XDG_DATA_HOME/WiiCompiled, else
 * $HOME/.local/share/WiiCompiled, else the working directory (runtime/include/runtime_config.h,
 * ApplicationDataDirectory). A PS5 app starts with neither variable set, and its working directory may be its read-only
 * /app0, so before anything runs the product is pointed at its writable folder: /data/ps5mkwii, so its files are in
 * /data/ps5mkwii/WiiCompiled. A value already set is kept.
 *
 * The same for the graphics driver's compiled shaders: RADV would keep them in /app0/radv-shader-cache, which the real
 * game's read-only package will not allow. It makes the folder itself.
 */
#include <stdlib.h>
#include <sys/stat.h>

/* Retro Rewind keeps its own, so neither game touches the other's settings and logs (apps/retro-rewind/prebuild.sh). */
#ifndef PS5MKWII_DATA_HOME
#define PS5MKWII_DATA_HOME "/data/ps5mkwii"
#endif

/* Priority 102: right after the CPU check (101), before every C++ static initialiser. At the default priority it ran
 * 68th of 71, after the runtime's statics had already loaded the config through the fallback (run 2026-12-21/03). */
__attribute__((constructor(102))) static void ps5mkwii_data_home(void)
{
    static const char kDataHome[] = PS5MKWII_DATA_HOME;
    mkdir("/data/ps5mkwii", 0777);
    mkdir(kDataHome, 0777); /* already there after the first launch */
    setenv("XDG_DATA_HOME", kDataHome, 0);
    setenv("MESA_SHADER_CACHE_DIR", "/data/ps5mkwii/pipeline-cache", 0);
}
