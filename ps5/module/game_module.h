/*
 * PS5MKWii: the game as a file of its own.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The app that can be shared holds no game code: WiiCompiled's runtime and this project's PS5 layers. The game's own code,
 * translated from the player's disc on their own computer, is one ELF shared object, game.elf, that the app loads as it starts.
 */
#ifndef PS5MKWII_GAME_MODULE_H
#define PS5MKWII_GAME_MODULE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PS5MKWII_GAME_MAGIC 0x4D474D57u /* "WMGM" */
#define PS5MKWII_GAME_LAYOUT 1u

/* What the runtime reads from the game, exported by game.elf as ps5mkwii_game. The rest goes the other way: the game registers its
 * functions with the runtime from its own constructors, as it does when both are one program. */
struct ps5mkwii_game
{
    uint32_t magic, layout;
    char build[65];     /* the runtime this game was compiled for (scripts/module_build_id.sh): both must be the same */
    uint8_t region;     /* kMkwGuestRegion */
    uint8_t retro;      /* 1: Retro Rewind */
    uint32_t sda1, sda2;
    uint32_t symbol_count;
    const uint32_t *symbol_addresses;
    const char *const *symbol_names;
    const char *setup_version;
    void (*initialize_data_sections)(void);
};

/* Loads the game before main. Returns why it could not, or NULL. */
const char *ps5mkwii_load_game(const char *path, const struct ps5mkwii_game **game);

/* Called while loading, once the game has said what it is and before any other code of its runs (game_host.cpp). */
void ps5mkwii_game_known(const struct ps5mkwii_game *game);

/* The runtime's functions and variables a game may use, by name (generated: scripts/module_exports.py). */
struct ps5mkwii_export
{
    const char *name;
    void *address;
};
extern const struct ps5mkwii_export ps5mkwii_exports[];
extern const unsigned ps5mkwii_export_count;

#ifdef __cplusplus
}
#endif
#endif
