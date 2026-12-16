/*
 * PS5MKWii: where WiiCompiled's product keeps its files on the console.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The runtime puts its Config.toml, logs, caches and NAND under $XDG_DATA_HOME/WiiCompiled, else
 * $HOME/.local/share/WiiCompiled, else the working directory (runtime/include/runtime_config.h,
 * ApplicationDataDirectory). A PS5 app starts with neither variable set, and its working directory may be its read-only
 * /app0, so before anything runs the product is pointed at its writable folder: /data/ps5mkwii, so its files are in
 * /data/ps5mkwii/WiiCompiled. A value already set is kept.
 */
#include <stdlib.h>
#include <sys/stat.h>

__attribute__((constructor)) static void ps5mkwii_data_home(void)
{
    static const char kDataHome[] = "/data/ps5mkwii";
    mkdir(kDataHome, 0777); /* already there after the first launch */
    setenv("XDG_DATA_HOME", kDataHome, 0);
}
