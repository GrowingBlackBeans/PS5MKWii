/*
 * PS5MKWii: the app's side of game.elf (game_module.h): loads it before the runtime's own constructors run, and stands in for the
 * few things the runtime takes from the game's code when both are one program.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * This file must not see the runtime's declarations: it defines, as variables it can fill, what they call constants.
 */
#include "game_module.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef PS5MKWII_GAME_FILE
#define PS5MKWII_GAME_FILE "/data/ps5mkwii/game.elf"
#endif

extern "C"
{
    uint8_t kMkwGuestRegion;
    // Names for crash reports. The runtime reads the arrays in place, so they are copied; the game has about 29,000.
    uint32_t kGuestMapSymbolCount;
    uint32_t kGuestMapSymbolAddresses[1 << 16];
    const char *kGuestMapSymbolNames[1 << 16];
}
namespace GuestSmallData
{
uint32_t kSda1Base, kSda2Base;
} // namespace GuestSmallData
const char *kMkwSetupVersion = "";

static const ps5mkwii_game *g_game;

extern "C" void InitializeDataSections()
{
    g_game->initialize_data_sections();
}

extern "C" bool ps5mkwii_game_is_retro()
{
    return g_game != nullptr && g_game->retro != 0;
}

#ifdef __PROSPERO__
extern "C" int sceKernelSendNotificationRequest(uint32_t device, void *request, size_t size, int blocking);
extern "C" int sceSystemServiceHideSplashScreen();

static void tell(const char *text)
{
    static struct
    {
        char unused[45];
        char message[3075];
    } request;
    snprintf(request.message, sizeof(request.message), "%s", text);
    sceKernelSendNotificationRequest(0, &request, sizeof(request), 0);
}
#else
static void tell(const char *) {}
#endif

// After the data folder is set (102, ps5/product/data_home.c) and before every C++ static the game's constructors may use.
__attribute__((constructor(103))) static void load_game()
{
    const char *path = getenv("PS5MKWII_GAME_FILE");
    if (path == nullptr)
        path = PS5MKWII_GAME_FILE;
    // The runtime's constants first: they are filled as soon as the game has said what it is, before its constructors run.
    if (const char *why = ps5mkwii_load_game(path, &g_game))
    {
        char text[640];
        snprintf(text, sizeof(text), "PS5MKWii: %s\nThe app holds no game. Build yours from your own disc:\ngithub.com/GrowingBlackBeans/PS5MKWii", why);
        fprintf(stderr, "%s\n", text);
        tell(text);
        sleep(3); // long enough for the message to be taken
        _exit(1);
    }
}

// Called by the loader between the two.
extern "C" void ps5mkwii_game_known(const ps5mkwii_game *game)
{
    kMkwGuestRegion = game->region;
    GuestSmallData::kSda1Base = game->sda1;
    GuestSmallData::kSda2Base = game->sda2;
    kMkwSetupVersion = game->setup_version;
    kGuestMapSymbolCount = game->symbol_count < (1u << 16) ? game->symbol_count : 0;
    memcpy(kGuestMapSymbolAddresses, game->symbol_addresses, kGuestMapSymbolCount * sizeof(uint32_t));
    memcpy(kGuestMapSymbolNames, game->symbol_names, kGuestMapSymbolCount * sizeof(char *));
}
