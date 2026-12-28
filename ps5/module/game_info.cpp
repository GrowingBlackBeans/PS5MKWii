/* PS5MKWii: what game.elf tells the app about itself (game_module.h). Compiled into the game, with its region's headers.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "game_module.h"

extern "C" const uint8_t kMkwGuestRegion;
extern "C" const uint32_t kGuestMapSymbolCount;
extern "C" const uint32_t kGuestMapSymbolAddresses[];
extern "C" const char *const kGuestMapSymbolNames[];
extern "C" void InitializeDataSections();
extern const char *const kMkwSetupVersion;
namespace GuestSmallData
{
extern const uint32_t kSda1Base;
extern const uint32_t kSda2Base;
} // namespace GuestSmallData

extern "C" __attribute__((visibility("default"))) const ps5mkwii_game *ps5mkwii_game_info()
{
    static ps5mkwii_game game; // filled here, not by a constructor: the app reads this before it runs any
    game.magic = PS5MKWII_GAME_MAGIC;
    game.layout = PS5MKWII_GAME_LAYOUT;
    static_assert(sizeof(PS5MKWII_BUILD_ID) <= sizeof(game.build));
    for (unsigned i = 0; i < sizeof(PS5MKWII_BUILD_ID); ++i)
        game.build[i] = PS5MKWII_BUILD_ID[i];
    game.region = kMkwGuestRegion;
    game.retro = PS5MKWII_RETRO;
    game.sda1 = GuestSmallData::kSda1Base;
    game.sda2 = GuestSmallData::kSda2Base;
    game.symbol_count = kGuestMapSymbolCount;
    game.symbol_addresses = kGuestMapSymbolAddresses;
    game.symbol_names = kGuestMapSymbolNames;
    game.setup_version = kMkwSetupVersion;
    game.initialize_data_sections = InitializeDataSections;
    return &game;
}
