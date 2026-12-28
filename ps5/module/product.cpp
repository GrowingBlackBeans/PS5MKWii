/* PS5MKWii: which of WiiCompiled's products is running: the one game.elf says it is (game_host.cpp).
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "runtime_product.h"

extern "C" bool ps5mkwii_game_is_retro();

namespace RuntimeProduct
{
const Descriptor &Active() noexcept
{
    static constexpr Descriptor base{Kind::BaseGame, "Mario Kart Wii"}, retro{Kind::RetroRewind, "Retro Rewind"};
    return ps5mkwii_game_is_retro() ? retro : base;
}
} // namespace RuntimeProduct
