/**
 * @file rom_assets.h
 * @brief Named declarations for recovered stock v1.28 flash bitmap, font, and palette assets.
 */

#ifndef TC22_ROM_ASSETS_H
#define TC22_ROM_ASSETS_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t bitmap[32];
    uint8_t gbk[2];
} gbk16_entry_t;

typedef struct {
    uint8_t gbk[2];
    uint8_t bitmap[144];
} gbk24_entry_t;

typedef struct {
    uint8_t gbk[2];
    uint8_t bitmap[256];
} gbk32_entry_t;

typedef struct {
    uint8_t ascii_6x12[95][12];     /* +0x0000: 6x12 1bpp ASCII glyphs (' '..'~') */
    uint8_t ascii_8x16[95][16];     /* +0x0474: 8x16 1bpp ASCII glyphs (' '..'~') */
    uint8_t ascii_16x32[95][64];    /* +0x0A64: 16x32 1bpp ASCII glyphs (' '..'~') */
    uint8_t digits_40x80[11][400];  /* +0x2224: 40x80 1bpp digits '0'..'9' + space ([10] @ +0x31C4) */
    uint8_t ascii_12x24[95][72];    /* +0x3354: 12x24 2bpp ASCII glyphs (' '..'~') */
    uint8_t digits_54x36[11][243];  /* +0x4E0C: 54x36 1bpp glyphs */
    uint8_t pad[3];                 /* +0x587D: 4-byte alignment padding to 0x08025580 */
} tc22_font_table_t;

_Static_assert(sizeof(gbk16_entry_t) == 34U, "gbk16_entry_t stride must match stock 34B");
_Static_assert(sizeof(gbk24_entry_t) == 146U, "gbk24_entry_t stride must match stock 146B");
_Static_assert(sizeof(gbk32_entry_t) == 258U, "gbk32_entry_t stride must match stock 258B");
_Static_assert(offsetof(tc22_font_table_t, ascii_8x16) == 0x0474U, "ascii_8x16 offset");
_Static_assert(offsetof(tc22_font_table_t, ascii_16x32) == 0x0A64U, "ascii_16x32 offset");
_Static_assert(offsetof(tc22_font_table_t, digits_40x80) == 0x2224U, "digits_40x80 offset");
_Static_assert(offsetof(tc22_font_table_t, ascii_12x24) == 0x3354U, "ascii_12x24 offset");
_Static_assert(offsetof(tc22_font_table_t, digits_54x36) == 0x4E0CU, "digits_54x36 offset");
_Static_assert(sizeof(tc22_font_table_t) == 0x5880U, "tc22_font_table_t size");

/* .rom_assets partition (0x0800C130..0x08028B67, 117,304 bytes) */
extern const uint16_t          g_asset_tool_c470[21U * 205U];
extern const uint16_t          g_asset_tool_c115[21U * 205U];
extern const uint16_t          g_asset_tool_t12[21U * 205U];
extern const uint16_t          g_asset_tool_c245[23U * 205U];
extern const uint16_t          g_asset_tool_c210[21U * 205U];
extern const gbk16_entry_t     g_gbk16_table[3U];
extern const gbk24_entry_t     g_gbk24_table[203U];
extern const gbk32_entry_t     g_gbk32_table[28U];
extern const tc22_font_table_t g_font_tables;
extern const uint8_t           g_font_digits_67x90[10U][804U];
extern const uint8_t           g_asset_pwr_grad[160U][36U];

/* Trailing asset partitions (0x08040900..0x080661FF) */
extern const uint16_t          g_stock_style_colors[128U];
extern const uint8_t           g_stock_bg_image[240U * 320U * 2U];

#endif /* TC22_ROM_ASSETS_H */
