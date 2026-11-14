/**
 * @file style_assets.c
 * @brief Named C reconstruction of the 256-byte stock style/color palette partition at 0x08040900 (v1.28).
 *
 * Replaces raw binary inclusion of src/stock_style.bin in .style_assets while
 * preserving exact 256/256 byte identity against TC24_TC22_1.28_20260509.bin.
 */

#include <stdint.h>

__attribute__((section(".style_assets"), used, aligned(4)))
const uint16_t g_stock_style_colors[128] = {
    0xFFFFU, /* [0] Primary foreground (White) */
    0xFE92U, /* [1] Highlight / warm accent */
    0xB73EU, /* [2] Secondary label / cyan-grey */
    0xDEFBU, /* [3] Muted text / light grey */
    0xF800U, /* [4] Alert / active red */
    /* [5..127] Zero-initialized trailing palette slots */
};
