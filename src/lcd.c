/**
 * @file lcd.c
 * @brief 8080 Parallel LCD driver and 2D graphics routines matching Geeboon TC22 v1.28.
 *
 * Implements the stock 0x0802A084..0x0802C7FC and 0x0802DE4C..0x0802DF28 functions:
 *   - 0x0802A084: LCD_DrawProgressBar
 *   - 0x0802A118: LCD_ShowString_std
 *   - 0x0802A234: LCD_DrawGBKChar (sizes 16, 24, 32)
 *   - 0x0802A4B0: LCD_DrawChar (sizes 12, 16, 24, 32, 54, 80)
 *   - 0x0802A7D4: LCD_ShowString_big
 *   - 0x0802A8B0 / 0x0802A8DA / 0x0802A8DC / 0x0802A8EE: Bus / Data / Cmd
 *   - 0x0802A902 / 0x0802A93C / 0x0802A97E: SetAddrWindow / Fill / FastDrawPoint
 *   - 0x0802A9B6 / 0x0802A9D0: GetLangStringMeta / GetLangString
 *   - 0x0802BC78 / 0x0802BC94 / 0x0802BCE4 / 0x0802BD08 / 0x0802BD2E: Color & lines/rect
 *   - 0x0802BDC4 / 0x0802C06C / 0x0802C094 / 0x0802C0C4 / 0x0802C1D0: RoundRect & helpers
 *   - 0x0802C27C / 0x0802C2A0 / 0x0802C2F4 / 0x0802C394: Blend & raw bitmaps
 *   - 0x0802C480 / 0x0802C558 / 0x0802C570 / 0x0802C6CC: Font numbers & packed bitmaps
 *   - 0x0802DE4C / 0x0802DE84: LCD_ReadPicPixel / LCD_DrawRGB565Tile
 */
#include "tc22_hw.h"
#include "lcd.h"
#include "rom_assets.h"

#define GPIOB_BSRR          (*(volatile uint32_t *)0x40010C10U)
#define GPIOB_BRR           (*(volatile uint32_t *)0x40010C14U)
#define GPIOC_BSRR          (*(volatile uint32_t *)0x40011010U)
#define GPIOD_BSRR          (*(volatile uint32_t *)0x40011410U)
#define GPIOD_BRR           (*(volatile uint32_t *)0x40011414U)

#define g_lcd_lang_buf      ((const char *)0x20001E08U)
#define g_lcd_fg_color      (*(volatile uint16_t *)0x20001E1CU)
#define g_tile_pixel_cnt    (*(volatile uint32_t *)0x20003AD4U)
#define g_settings_bytes    ((const volatile uint8_t *)0x20000430U)

/* --------------------------------------------------------------------------
 * Low-level 8080 parallel bus & window primitives
 * -------------------------------------------------------------------------- */

/**
 * @brief Write an 8-bit value to the LCD 8080 bus (GPIOC D0..D7, GPIOD.2=WR, GPIOB.4=CS/WR).
 * Matches stock 0x0802A8B0.
 */
void LCD_WriteBus8(uint8_t b)
{
    GPIOD_BRR  = 0x00000004U;
    GPIOB_BRR  = 0x00000010U;
    GPIOC_BSRR = (0x00FF0000U & (~((uint32_t)b) << 16)) | (uint32_t)b;
    GPIOB_BSRR = 0x00000010U;
    GPIOD_BSRR = 0x00000004U;
}

/**
 * @brief Write 8-bit data byte to LCD (RS=1). Matches stock 0x0802A8DA.
 */
void LCD_WriteData8(uint8_t b)
{
    LCD_WriteBus8(b);
}

/**
 * @brief Write 16-bit big-endian RGB565 value to LCD bus. Matches stock 0x0802A8DC.
 */
void LCD_WriteData16(uint16_t val)
{
    LCD_WriteBus8((uint8_t)(val >> 8));
    LCD_WriteBus8((uint8_t)(val & 0xFFU));
}

/**
 * @brief Write 8-bit command to LCD controller (RS=0 during strobe, then RS=1).
 * Matches stock 0x0802A8EE.
 */
void LCD_WriteCmd8(uint8_t cmd)
{
    GPIOB_BRR  = 0x08U;                          /* RS = 0 (command) */
    LCD_WriteBus8(cmd);
    GPIOB_BSRR = 0x08U;                          /* RS = 1 (data) */
}

/**
 * @brief Set LCD GRAM active write window (x0..x1, y0..y1) and issue RAMWR (0x2C).
 * Matches stock 0x0802A902.
 */
void LCD_SetAddrWindow(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    LCD_WriteCmd8(0x2AU);
    LCD_WriteData16(x0);
    LCD_WriteData16(x1);
    LCD_WriteCmd8(0x2BU);
    LCD_WriteData16(y0);
    LCD_WriteData16(y1);
    LCD_WriteCmd8(0x2CU);
}

/**
 * @brief Solid fill inclusive rectangle [x0..x1] x [y0..y1] with 16-bit RGB565 color.
 * Matches stock 0x0802A93C.
 */
void LCD_Fill(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint16_t color)
{
    LCD_SetAddrWindow(x0, y0, x1, y1);
    for (uint32_t y = y0; y <= y1; y++) {
        for (uint32_t x = x0; x <= x1; x++) {
            LCD_WriteData16(color);
        }
    }
}

/**
 * @brief Draw a single pixel at (x, y) with the given RGB565 color.
 * Matches stock 0x0802A97E.
 */
void LCD_FastDrawPoint(uint16_t x, uint16_t y, uint16_t color)
{
    LCD_SetAddrWindow(x, y, x, y);
    LCD_WriteData16(color);
}

/**
 * @brief Fill a rectangle specified by (x, y, w, h).
 * Matches stock 0x0802C06C.
 */
void LCD_FillRectWH(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color)
{
    if (w == 0U || h == 0U) {
        return;
    }
    LCD_Fill(x, y, (uint16_t)(x + w - 1U), (uint16_t)(y + h - 1U), color);
}

/**
 * @brief Draw a pixel at (px, py) clipped to inclusive bounds [clip_x0..clip_x1] x [clip_y0..clip_y1].
 * Matches stock 0x0802C094.
 */
void LCD_DrawPixelClipped(uint16_t clip_x0, uint16_t clip_y0,
                          uint16_t clip_x1, uint16_t clip_y1,
                          uint16_t px, uint16_t py, uint16_t color)
{
    if (px >= clip_x0 && px <= clip_x1 && py >= clip_y0 && py <= clip_y1) {
        uint16_t prev = g_lcd_fg_color;
        g_lcd_fg_color = color;
        LCD_FastDrawPoint(px, py, color);
        g_lcd_fg_color = prev;
    }
}

/* --------------------------------------------------------------------------
 * Localization helpers
 * -------------------------------------------------------------------------- */

/**
 * @brief Return localized string pointer from menu/label metadata struct ({id, cn_ptr, en_ptr}).
 * Matches stock 0x0802A9B6.
 */
const char *GetLangStringMeta(const uint8_t *meta)
{
    uint8_t lang = g_settings_bytes[18];
    const uint32_t *m = (const uint32_t *)meta;
    if (lang == 0U) {
        return (const char *)(uintptr_t)m[1];
    }
    if (lang == 1U) {
        return (const char *)(uintptr_t)m[2];
    }
    return g_lcd_lang_buf;
}

/**
 * @brief Return cn (lang==0) or en (lang==1) string pointer based on active language setting.
 * Matches stock 0x0802A9D0.
 */
const char *GetLangString(const char *cn, const char *en)
{
    uint8_t lang = g_settings_bytes[18];
    if (lang == 0U) {
        return cn;
    }
    if (lang == 1U) {
        return en;
    }
    return g_lcd_lang_buf;
}

/* --------------------------------------------------------------------------
 * Color, background picture & 2D primitive helpers
 * -------------------------------------------------------------------------- */

/**
 * @brief Convert 24-bit 0x00RRGGBB color to 16-bit RGB565.
 * Matches stock 0x0802BC78.
 */
uint16_t RGB888_to_RGB565(uint32_t rgb)
{
    return (uint16_t)((((rgb >> 19) & 0x1FU) << 11) |
                      (((rgb >> 10) & 0x3FU) << 5)  |
                      ((rgb >> 3) & 0x1FU));
}

/**
 * @brief Read one big-endian RGB565 pixel from the stock 320x240 background image (0x08040A00).
 * Matches stock 0x0802DE4C.
 */
uint16_t LCD_ReadPicPixel(uint16_t x, uint16_t y)
{
    const uint8_t *pic = g_stock_bg_image;
    uint32_t px = (uint32_t)(x % LCD_WIDTH);
    uint32_t py = (uint32_t)(y % LCD_HEIGHT);
    uint32_t off = (py * LCD_WIDTH + px) * 2U;
    return (uint16_t)(((uint16_t)pic[off] << 8) | (uint16_t)pic[off + 1U]);
}

/**
 * @brief Copy a (w x h) region from the stock background image (0x08040A00) to the LCD.
 * Matches stock 0x0802DE84.
 */
void LCD_DrawRGB565Tile(uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    const uint8_t *pic = g_stock_bg_image;
    uint32_t total = 0U;

    LCD_SetAddrWindow(x, y, (uint16_t)(x + w - 1U), (uint16_t)(y + h - 1U));
    for (int32_t py = (int32_t)y; py < (int32_t)y + (int32_t)h; py++) {
        uint32_t mod_y = (uint32_t)(py % (int32_t)LCD_HEIGHT);
        for (uint32_t px = x; px < (uint32_t)x + (uint32_t)w; px++) {
            uint32_t mod_x = px % LCD_WIDTH;
            uint32_t off = (mod_y * LCD_WIDTH + mod_x) * 2U;
            LCD_WriteData8(pic[off]);
            LCD_WriteData8(pic[off + 1U]);
        }
        total += w;
    }
    g_tile_pixel_cnt = (uint16_t)total;
}

/**
 * @brief Fast 5-bit alpha blend between bg and fg RGB565 colors using 0x07E0F81F mask.
 * Matches stock 0x0802C27C.
 */
uint16_t LCD_Blend565(uint16_t bg, uint16_t fg, uint8_t alpha5)
{
    const uint32_t mask = 0x07E0F81FU;
    uint32_t bg32 = ((uint32_t)bg | ((uint32_t)bg << 16)) & mask;
    uint32_t fg32 = ((uint32_t)fg | ((uint32_t)fg << 16)) & mask;
    uint32_t blended = (bg32 + (((fg32 - bg32) * (uint32_t)alpha5) >> 5)) & mask;
    return (uint16_t)(blended | (blended >> 16));
}

/**
 * @brief Draw a 3x3 solid dot block clamped at 0 on top/left (used in font mode 2).
 * Matches stock 0x0802BC94.
 */
void LCD_DrawDot3x3(uint16_t x, uint16_t y, uint16_t color)
{
    uint16_t x0 = (x != 0U) ? (uint16_t)(x - 1U) : 0U;
    uint16_t y0 = (y != 0U) ? (uint16_t)(y - 1U) : 0U;
    int32_t y_end = (int32_t)y + 2;
    int32_t x_end = (int32_t)x + 2;

    for (int32_t py = (int32_t)y0; py < y_end; py++) {
        for (int32_t px = (int32_t)x0; px < x_end; px++) {
            LCD_FastDrawPoint((uint16_t)px, (uint16_t)py, color);
        }
    }
}

/**
 * @brief Draw an inclusive vertical line from (x, y) to (x, y + h).
 * Matches stock 0x0802BCE4.
 */
void LCD_DrawVLine(uint16_t x, uint16_t y, uint16_t h, uint16_t color)
{
    if (h == 0U || (int16_t)x >= 321 || (int16_t)y >= 241) {
        return;
    }
    LCD_Fill(x, y, x, (uint16_t)(y + h), color);
}

/**
 * @brief Draw an inclusive horizontal line from (x, y) to (x + w, y).
 * Matches stock 0x0802BD08.
 */
void LCD_DrawHLine(uint16_t x, uint16_t y, uint16_t w, uint16_t color)
{
    if (w == 0U || (int16_t)x >= 321 || (int16_t)y >= 241) {
        return;
    }
    LCD_Fill(x, y, (uint16_t)(x + w), y, color);
}

/**
 * @brief Draw a 1px rectangle outline with corners (x, y) and (x + w, y + h).
 * Matches stock 0x0802BD2E.
 */
void LCD_DrawRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color)
{
    if (w != 0U && x < 321U) {
        uint16_t x1 = (uint16_t)(x + w);
        if (y < 241U) {
            LCD_Fill(x, y, x1, y, color);
        }
        uint16_t y_bot = (uint16_t)(y + h);
        if (y_bot < 241U) {
            LCD_Fill(x, y_bot, x1, y_bot, color);
        }
    }
    if (h != 0U) {
        uint16_t y1 = (uint16_t)(y + h);
        if (x < 321U && y < 241U) {
            LCD_Fill(x, y, x, y1, color);
        }
        uint16_t x_right = (uint16_t)(x + w);
        if (x_right < 321U && y < 241U) {
            LCD_Fill(x_right, y, x_right, y1, color);
        }
    }
}

/**
 * @brief Plot 8 symmetric circle points clipped to [clip_x0..clip_x1] x [clip_y0..clip_y1].
 * Matches stock 0x0802C0C4.
 */
static void UI_DrawCornerOctant(uint16_t clip_x0, uint16_t clip_y0,
                                uint16_t clip_x1, uint16_t clip_y1,
                                int32_t cx, int32_t cy, int32_t dx, int32_t dy,
                                uint16_t color)
{
    LCD_DrawPixelClipped(clip_x0, clip_y0, clip_x1, clip_y1, (uint16_t)(cx + dx), (uint16_t)(cy - dy), color);
    LCD_DrawPixelClipped(clip_x0, clip_y0, clip_x1, clip_y1, (uint16_t)(cx + dy), (uint16_t)(cy - dx), color);
    LCD_DrawPixelClipped(clip_x0, clip_y0, clip_x1, clip_y1, (uint16_t)(cx + dy), (uint16_t)(cy + dx), color);
    LCD_DrawPixelClipped(clip_x0, clip_y0, clip_x1, clip_y1, (uint16_t)(cx + dx), (uint16_t)(cy + dy), color);
    LCD_DrawPixelClipped(clip_x0, clip_y0, clip_x1, clip_y1, (uint16_t)(cx - dx), (uint16_t)(cy + dy), color);
    LCD_DrawPixelClipped(clip_x0, clip_y0, clip_x1, clip_y1, (uint16_t)(cx - dy), (uint16_t)(cy + dx), color);
    LCD_DrawPixelClipped(clip_x0, clip_y0, clip_x1, clip_y1, (uint16_t)(cx - dy), (uint16_t)(cy - dx), color);
    LCD_DrawPixelClipped(clip_x0, clip_y0, clip_x1, clip_y1, (uint16_t)(cx - dx), (uint16_t)(cy - dy), color);
}

/**
 * @brief Clipped circle helper used by UI_DrawRoundRect outline mode (matches stock 0x0802C1D0).
 */
static void UI_DrawClippedCircle(uint16_t clip_x0, uint16_t clip_y0,
                                 uint16_t clip_x1, uint16_t clip_y1,
                                 int32_t cx, int32_t cy, int32_t radius,
                                 uint16_t color, uint8_t filled)
{
    int32_t x = 0;
    int32_t y = radius;
    int32_t d = 3 - 2 * radius;

    if (d < 0) {
        return;
    }
    while (y >= x) {
        if (filled != 0U) {
            for (int32_t k = x; k <= y; k++) {
                UI_DrawCornerOctant(clip_x0, clip_y0, clip_x1, clip_y1, cx, cy, x, k, color);
            }
        } else {
            UI_DrawCornerOctant(clip_x0, clip_y0, clip_x1, clip_y1, cx, cy, x, y, color);
        }
        x++;
        if (d < 0) {
            d += 4 * x + 6;
        } else {
            d += 4 * (x - y) + 10;
            y--;
        }
    }
}

/**
 * @brief Draw a filled or outlined rounded rectangle.
 * Matches stock 0x0802BDC4.
 */
void UI_DrawRoundRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                      uint16_t r, uint8_t filled, uint16_t color)
{
    uint16_t h_even = ((h % 2U) != 0U) ? (uint16_t)(h + 1U) : h;
    uint16_t x_left_c = (uint16_t)(x + r);

    if (filled != 0U) {
        LCD_FillRectWH(x_left_c, y, (uint16_t)(w - 2U * r + 1U), h, color);

        uint32_t lim = (uint32_t)(((707U * (uint32_t)r) / 1000U) + 1U);
        if (lim == 0U) {
            return;
        }
        uint32_t r2 = (uint32_t)r * (uint32_t)r + ((uint32_t)r >> 1);
        uint32_t cx = 1U;
        uint32_t cy = r;
        uint16_t span = (uint16_t)(h - 2U * r);
        uint16_t x_right_c = (uint16_t)(x + w - r);
        uint16_t y_top_c = (uint16_t)(y + r);

        do {
            if (r2 < (cx * cx + cy * cy)) {
                if (lim < cy) {
                    uint16_t seg_h = (uint16_t)(span + (uint16_t)(cx << 1) - 3U);
                    uint16_t py = (uint16_t)(y_top_c - (uint16_t)cx + 1U);
                    if (seg_h != 0U && py < 241U) {
                        uint16_t px1 = (uint16_t)(x_right_c + cy);
                        uint16_t px2 = (uint16_t)(x_left_c - cy);
                        if (px1 < 321U) {
                            LCD_Fill(px1, py, px1, (uint16_t)(seg_h + py), color);
                        }
                        if (px2 < 321U) {
                            LCD_Fill(px2, py, px2, (uint16_t)(seg_h + py), color);
                        }
                    }
                }
                cy--;
            }
            {
                uint16_t seg_h = (uint16_t)(span + (uint16_t)(cy << 1) - 1U);
                uint16_t py = (uint16_t)(y_top_c - (uint16_t)cy);
                if (seg_h != 0U && py < 241U) {
                    uint16_t px1 = (uint16_t)(x_right_c + cx);
                    uint16_t px2 = (uint16_t)(x_left_c - cx);
                    if (px1 < 321U) {
                        LCD_Fill(px1, py, px1, (uint16_t)(seg_h + py), color);
                    }
                    if (px2 < 321U) {
                        LCD_Fill(px2, py, px2, (uint16_t)(seg_h + py), color);
                    }
                }
            }
            cx++;
        } while (lim >= cx);
    } else {
        uint16_t straight_w = (uint16_t)(w - 2U * r);
        uint16_t straight_h = (uint16_t)(h - 2U * r);
        LCD_DrawHLine(x_left_c, y, straight_w, color);
        LCD_DrawHLine(x_left_c, (uint16_t)(y + h - 1U), straight_w, color);
        LCD_DrawVLine(x, (uint16_t)(y + r), straight_h, color);
        LCD_DrawVLine((uint16_t)(x + w), (uint16_t)(y + r), straight_h, color);

        UI_DrawClippedCircle(x, y, x_left_c, (uint16_t)(y + r),
                             x_left_c, (uint16_t)(y + r), r, color, 0U);
        UI_DrawClippedCircle(x, (uint16_t)(y + h_even - r), x_left_c, (uint16_t)(y + h_even - 1U),
                             x_left_c, (uint16_t)(y + h_even - r - 1U), r, color, 0U);
        UI_DrawClippedCircle((uint16_t)(x + w - r + 1U), y, (uint16_t)(x + w), (uint16_t)(y + r),
                             (uint16_t)(x + w - r), (uint16_t)(y + r), r, color, 0U);
        UI_DrawClippedCircle((uint16_t)(x + w - r + 1U), (uint16_t)(y + h_even - r),
                             (uint16_t)(x + w + 1U), (uint16_t)(y + h_even - 1U),
                             (uint16_t)(x + w - r - 1U), (uint16_t)(y + h_even - r - 1U),
                             r, color, 0U);
    }
}

/**
 * @brief Vertical progress/power bar rendered bottom-up from permille (0..1000).
 * Matches stock 0x0802A084.
 */
void LCD_DrawProgressBar(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                         uint16_t fg, uint16_t bg, int32_t permille)
{
    int32_t fill_h = (permille * (int32_t)h) / 1000;
    uint16_t empty_h = (uint16_t)((int32_t)h - fill_h);

    LCD_FillRectWH(x, y, w, empty_h, bg);
    LCD_FillRectWH(x, (uint16_t)(y + h - fill_h), w, (uint16_t)fill_h, fg);
}

/**
 * @brief Draw graph plot outline box (wrapper for legacy callers).
 */
void LCD_DrawGraphBox(uint16_t x, uint16_t y, uint16_t h, uint16_t color)
{
    LCD_DrawRect(x, y, 281U, h, color);
}

/* --------------------------------------------------------------------------
 * Bitmap & packed-image renderers
 * -------------------------------------------------------------------------- */

/**
 * @brief Blit big-endian RGB565 pixel buffer over (w x h) rectangle.
 * Matches stock 0x0802C2A0.
 */
void LCD_DrawRGB565Bitmap(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                          const uint8_t *be_pixels)
{
    LCD_SetAddrWindow(x, y, (uint16_t)(x + w - 1U), (uint16_t)(y + h - 1U));
    uint32_t idx = 0U;
    for (uint16_t col = 0U; col < w; col++) {
        for (uint16_t row = 0U; row < h; row++) {
            LCD_WriteData8(be_pixels[idx * 2U]);
            LCD_WriteData8(be_pixels[idx * 2U + 1U]);
            idx++;
        }
    }
}

/**
 * @brief Blit native little-endian uint16_t RGB565 buffer over (w x h) rectangle.
 */
void LCD_DrawRGB565Image(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                         const uint16_t *pixels)
{
    uint32_t count = (uint32_t)w * (uint32_t)h;
    LCD_SetAddrWindow(x, y, (uint16_t)(x + w - 1U), (uint16_t)(y + h - 1U));
    for (uint32_t i = 0U; i < count; i++) {
        LCD_WriteData16(pixels[i]);
    }
}

/**
 * @brief Draw 1bpp column-major MSB-first bitmap at (x, y) with size (w x h).
 * Matches stock 0x0802C2F4.
 */
void LCD_DrawMonoBitmap(const uint8_t *buf, uint16_t x, uint16_t y,
                        uint16_t w, uint16_t h, uint16_t fg, uint16_t bg,
                        uint8_t mode)
{
    uint16_t csize = (uint16_t)(w * ((uint16_t)(h + 7U) / 8U));
    if ((int16_t)csize < 1) {
        return;
    }

    uint16_t cx = x;
    uint16_t cy = y;
    for (uint16_t i = 0U; i < csize; i++) {
        uint8_t temp = buf[i];
        for (uint8_t t = 0U; t < 8U; t++) {
            if ((temp & (0x80U >> t)) != 0U) {
                LCD_FastDrawPoint(cx, cy, fg);
            } else if (mode == 0U) {
                LCD_FastDrawPoint(cx, cy, bg);
            } else if (mode == 3U) {
                LCD_FastDrawPoint(cx, cy, LCD_ReadPicPixel(cx, cy));
            }
            cy++;
            if ((uint16_t)(cy - y) == h) {
                cy = y;
                cx++;
                break;
            }
        }
    }
}

/**
 * @brief Draw packed 16-bit LE ARGB3444/alpha-RGB444 bitmap ([15:13]=alpha5>>2, R4/G5/B4).
 * Matches stock 0x0802C394.
 */
void LCD_DrawARGB1555Bitmap(const uint16_t *buf, uint16_t x, uint16_t y,
                            uint16_t w, uint16_t h, uint16_t bg, uint8_t mode)
{
    uint16_t idx = 0U;
    for (uint16_t row = 0U; row < h; row++) {
        uint16_t py = (uint16_t)(y + row);
        uint16_t px = x;
        for (uint16_t col = 0U; col < w; col++) {
            uint16_t p = buf[idx++];
            uint16_t base = (uint16_t)(((p << 3) & 0xF000U) |
                                       ((p << 2) & 0x07C0U) |
                                       ((p << 1) & 0x001EU));
            uint8_t alpha = (uint8_t)((p >> 11) & 0x1CU);
            uint16_t color = bg;

            if (alpha == 28U) {
                color = base;
            } else if (alpha == 0U) {
                if (mode == 0U) {
                    color = bg;
                } else if (mode == 1U) {
                    color = LCD_ReadPicPixel(px, py);
                }
            } else {
                uint16_t b = (mode == 1U) ? LCD_ReadPicPixel(px, py) : bg;
                color = LCD_Blend565(b, base, alpha);
            }
            LCD_FastDrawPoint(px, py, color);
            px++;
        }
    }
}

/**
 * @brief Draw fixed-width multi-digit number using a 1bpp column-major digit table (0..9).
 * Matches stock 0x0802C480.
 */
void LCD_DrawNumFromFont(const uint8_t *buf, uint16_t x, uint16_t y,
                         uint16_t w, uint16_t h, uint16_t num, uint8_t digits,
                         uint16_t fg, uint16_t bg, uint8_t mode)
{
    uint16_t bytes_per_glyph = (uint16_t)(w * ((uint16_t)(h + 7U) / 8U));
    uint8_t cur_x = (uint8_t)x;

    for (uint8_t rem = digits; rem != 0U; rem--) {
        uint32_t p_hi = 1U;
        for (uint8_t k = 0U; k < rem; k++) {
            p_hi *= 10U;
        }
        uint32_t p_lo = 1U;
        for (uint8_t k = 0U; k < (uint8_t)(rem - 1U); k++) {
            p_lo *= 10U;
        }
        uint8_t digit = (uint8_t)(((uint32_t)num % p_hi) / p_lo);
        LCD_DrawMonoBitmap(&buf[(uint32_t)digit * (uint32_t)bytes_per_glyph],
                           cur_x, y, w, h, fg, bg, mode);
        cur_x = (uint8_t)(cur_x + w);
    }
}

/**
 * @brief Read width & height from 5-byte bitmap header: [bpp, w_lo, w_hi, h_lo, h_hi].
 * Matches stock 0x0802C558.
 */
void Bitmap_ReadDimensions(const uint8_t *hdr, uint16_t *w, uint16_t *h)
{
    *w = (uint16_t)((uint16_t)hdr[1] | ((uint16_t)hdr[2] << 8));
    *h = (uint16_t)((uint16_t)hdr[3] | ((uint16_t)hdr[4] << 8));
}

/**
 * @brief Draw 5-byte-header row-major LSB-first anti-aliased bitmap at (x, y).
 * Matches stock 0x0802C570.
 */
void LCD_DrawHeaderBitmap(const uint8_t *hdr, uint16_t x, uint16_t y,
                          uint16_t fg, uint16_t bg, uint8_t mode)
{
    uint8_t bpp = hdr[0];
    int16_t w = (int16_t)((uint16_t)hdr[1] | ((uint16_t)hdr[2] << 8));
    int16_t h = (int16_t)((uint16_t)hdr[3] | ((uint16_t)hdr[4] << 8));
    const uint8_t *data = hdr + 5;

    if (h <= 0 || bpp == 0U) {
        return;
    }

    uint32_t levels = 1UL << bpp;
    uint8_t mask = (uint8_t)(levels - 1U);
    uint8_t ppb = (uint8_t)(8U / bpp);
    uint32_t step = 32U / levels;
    int32_t pix_idx = 0;

    for (int16_t row = 0; row < h; row++) {
        uint16_t py = (uint16_t)((int32_t)y + row);
        uint16_t px = x;
        for (int16_t col = 0; col < w; col++) {
            uint16_t byte_off = (uint16_t)(pix_idx / ppb);
            uint32_t bit_off = (uint32_t)(pix_idx % ppb) * (uint32_t)bpp;
            uint8_t val = (uint8_t)((data[byte_off] >> bit_off) & mask);
            uint8_t alpha = (val != 0U) ? (uint8_t)(((uint32_t)val + 1U) * step) : 0U;

            if (alpha == 0U) {
                if (mode == 0U) {
                    LCD_FastDrawPoint(px, py, bg);
                } else if (mode == 3U) {
                    LCD_FastDrawPoint(px, py, LCD_ReadPicPixel(px, py));
                }
            } else {
                uint16_t cur_bg = (mode == 3U) ? LCD_ReadPicPixel(px, py) : bg;
                uint16_t blended = LCD_Blend565(cur_bg, fg, alpha);
                LCD_FastDrawPoint(px, py, blended);
            }
            px++;
            pix_idx++;
        }
    }
}

/**
 * @brief Draw 2bpp or 4bpp MSB-first row-major bitmap with LUT blending.
 * Matches stock 0x0802C6CC.
 */
void LCD_DrawBitmapBpp(const uint8_t *buf, uint8_t bpp, uint16_t x, uint16_t y,
                       uint16_t w, uint16_t h, uint16_t fg, uint16_t bg,
                       uint8_t transparent)
{
    uint16_t lut[16];
    for (uint8_t i = 0U; i < 16U; i++) {
        lut[i] = 0U;
    }

    if (bpp == 2U) {
        lut[1] = LCD_Blend565(bg, fg, 11U);
        lut[2] = LCD_Blend565(bg, fg, 21U);
        lut[3] = LCD_Blend565(bg, fg, 32U);
    } else if (bpp == 4U) {
        for (uint8_t i = 0U; i < 16U; i++) {
            lut[i] = LCD_Blend565(bg, fg, (uint8_t)(i * 2U));
        }
    }

    uint8_t ppb = (uint8_t)(8U / bpp);
    int16_t total_bytes = (int16_t)((((int32_t)w * (int32_t)h) + ppb - 1) / ppb);
    if (total_bytes <= 0) {
        return;
    }

    uint16_t cx = x;
    uint16_t cy = y;
    for (int16_t b = 0; b < total_bytes; b++) {
        uint8_t temp = buf[b];
        for (uint16_t bit = 0U; bit < 8U; bit += bpp) {
            uint8_t val = (uint8_t)((temp >> (8U - bpp - bit)) & 0x03U);
            if (val != 0U) {
                LCD_FastDrawPoint(cx, cy, lut[val]);
            } else if (transparent == 0U) {
                LCD_FastDrawPoint(cx, cy, bg);
            }
            cx++;
            if ((uint16_t)(cx - x) == w) {
                cx = x;
                cy++;
                break;
            }
        }
    }
}

/* --------------------------------------------------------------------------
 * Font & text renderers (ASCII + GBK)
 * -------------------------------------------------------------------------- */

/**
 * @brief Internal clipped ASCII glyph drawer matching stock 0x0802A4B0.
 * Returns glyph width (size / 2).
 */
static uint16_t LCD_DrawChar_Clipped(uint16_t x, uint16_t y, uint16_t x_end, uint16_t y_end,
                                     uint16_t fg, uint16_t bg, uint8_t size,
                                     uint8_t ch, uint8_t mode)
{
    uint16_t w = (uint16_t)(size >> 1);
    uint16_t csize = (uint16_t)((((uint32_t)size + 7U) / 8U) * w);
    uint8_t idx = (ch >= 33U) ? (uint8_t)(ch - 32U) : 0U;
    const uint8_t *glyph = (const uint8_t *)0;

    if (size == 12U) {
        glyph = g_font_tables.ascii_6x12[idx];
    } else if (size == 16U) {
        glyph = g_font_tables.ascii_8x16[idx];
    } else if (size == 24U) {
        /* 2bpp LSB-first row-major 24x12 (72 bytes/glyph) */
        glyph = g_font_tables.ascii_12x24[idx];
        uint32_t pix_idx = 0U;
        for (uint16_t row = 0U; row < 24U; row++) {
            uint16_t py = (uint16_t)(y + row);
            for (uint16_t col = 0U; col < 12U; col++) {
                uint8_t val = (uint8_t)((glyph[pix_idx >> 2] >> ((col & 3U) * 2U)) & 0x03U);
                uint16_t px = (uint16_t)(x + col);
                uint16_t color = 0U;
                if (val == 3U) {
                    color = fg;
                    LCD_FastDrawPoint(px, py, color);
                } else if (val == 0U) {
                    if (mode == 0U) {
                        LCD_FastDrawPoint(px, py, bg);
                    } else if (mode == 3U) {
                        LCD_FastDrawPoint(px, py, LCD_ReadPicPixel(px, py));
                    } else if (mode != 1U) {
                        LCD_FastDrawPoint(px, py, color);
                    }
                } else {
                    uint16_t cur_bg = (mode == 3U) ? LCD_ReadPicPixel(px, py) : bg;
                    color = LCD_Blend565(cur_bg, fg, (uint8_t)(val << 3));
                    LCD_FastDrawPoint(px, py, color);
                }
                pix_idx++;
            }
        }
        return w;
    } else if (size == 32U) {
        glyph = g_font_tables.ascii_16x32[idx];
    } else if (size == 54U) {
        /* 1bpp LSB-first row-major 54x36 (243 bytes/glyph, '/'..'9') */
        uint8_t d = (uint8_t)(idx - 15U);
        glyph = (d <= 10U)
              ? g_font_tables.digits_54x36[d]
              : (const uint8_t *)0;
        for (uint16_t row = 0U; row < 54U; row++) {
            uint16_t py = (uint16_t)(y + row);
            for (uint16_t col = 0U; col < 36U; col++) {
                uint32_t bit_idx = (uint32_t)row * 36U + (uint32_t)col;
                uint8_t bit = (glyph != (const uint8_t *)0)
                            ? (uint8_t)((glyph[bit_idx >> 3] >> (bit_idx & 7U)) & 1U)
                            : 0U;
                uint16_t px = (uint16_t)(x + col);
                if (bit != 0U) {
                    LCD_FastDrawPoint(px, py, fg);
                } else if (mode == 0U) {
                    LCD_FastDrawPoint(px, py, bg);
                } else if (mode == 3U) {
                    LCD_FastDrawPoint(px, py, LCD_ReadPicPixel(px, py));
                } else if (mode != 1U) {
                    LCD_FastDrawPoint(px, py, 0U);
                }
            }
        }
        return 36U;
    } else if (size == 80U) {
        uint8_t d = (uint8_t)(idx - 16U);
        glyph = (d < 10U)
              ? g_font_tables.digits_40x80[d]
              : g_font_tables.digits_40x80[10];
    } else {
        return w;
    }

    if ((int16_t)csize <= 0) {
        return w;
    }

    /* 1bpp column-major MSB-first loop for sizes 12, 16, 32, 80 */
    uint16_t cx = x;
    uint16_t cy = y;
    for (uint16_t i = 0U; i < csize; i++) {
        if (x_end < cx) {
            return w;
        }
        uint8_t temp = glyph[i];
        for (uint8_t t = 0U; t < 8U; t++) {
            if (cy <= y_end) {
                if ((temp & (0x80U >> t)) != 0U) {
                    if (mode == 2U) {
                        LCD_DrawDot3x3(cx, cy, fg);
                    } else {
                        LCD_FastDrawPoint(cx, cy, fg);
                    }
                } else if (mode == 0U) {
                    LCD_FastDrawPoint(cx, cy, bg);
                } else if (mode == 3U) {
                    LCD_FastDrawPoint(cx, cy, LCD_ReadPicPixel(cx, cy));
                }
            }
            cy++;
            if ((uint16_t)(cy - y) == size) {
                cy = y;
                cx++;
                break;
            }
        }
    }
    return w;
}

/**
 * @brief Public ASCII character draw wrapper.
 */
uint16_t LCD_DrawChar(uint16_t x, uint16_t y, uint8_t ch,
                      uint16_t fg, uint16_t bg, uint8_t size, uint8_t mode)
{
    return LCD_DrawChar_Clipped(x, y, (uint16_t)(LCD_WIDTH - 1U),
                                (uint16_t)(LCD_HEIGHT - 1U),
                                fg, bg, size, ch, mode);
}

/**
 * @brief Internal clipped GBK Chinese character drawer matching stock 0x0802A234.
 */
static void LCD_DrawGBKChar_Clipped(uint16_t x, uint16_t y, uint16_t x_end, uint16_t y_end,
                                    uint16_t fg, uint16_t bg, uint8_t size,
                                    const uint8_t *gbk, uint8_t mode)
{
    uint16_t csize = (uint16_t)((((uint32_t)size + 7U) / 8U) * (uint32_t)size);
    const uint8_t *table;
    uint16_t count;
    uint16_t stride;

    if (size == 16U) {
        /* 3 entries @ 0x08016C98: 32 bytes bitmap followed by 2 bytes GBK code */
        table = (const uint8_t *)g_gbk16_table;
        stride = (uint16_t)(csize + 2U);
        const uint8_t *bitmap = (const uint8_t *)0;
        for (uint8_t k = 0U; k < 3U; k++) {
            const uint8_t *entry = table + (uint32_t)k * stride;
            if (entry[csize] == gbk[0] && entry[csize + 1U] == gbk[1]) {
                bitmap = entry;
                break;
            }
        }
        if (bitmap == (const uint8_t *)0 || (int16_t)csize <= 0) {
            return;
        }
        uint16_t cx = x;
        uint16_t cy = y;
        for (uint16_t i = 0U; i < csize; i++) {
            if (x_end < cx) {
                return;
            }
            uint8_t temp = bitmap[i];
            for (uint8_t t = 0U; t < 8U; t++) {
                if (cy <= y_end) {
                    if ((temp & (0x80U >> t)) != 0U) {
                        if (mode == 2U) {
                            LCD_DrawDot3x3(cx, cy, fg);
                        } else {
                            LCD_FastDrawPoint(cx, cy, fg);
                        }
                    } else if (mode == 0U) {
                        LCD_FastDrawPoint(cx, cy, bg);
                    } else if (mode == 3U) {
                        LCD_FastDrawPoint(cx, cy, LCD_ReadPicPixel(cx, cy));
                    }
                }
                cy++;
                if ((uint16_t)(cy - y) == 16U) {
                    cy = y;
                    cx++;
                    break;
                }
            }
        }
        return;
    }

    if (size == 24U) {
        table = (const uint8_t *)g_gbk24_table;
        stride = 146U;
        count = 203U;
    } else if (size == 32U) {
        table = (const uint8_t *)g_gbk32_table;
        stride = 258U;
        count = 114U;
    } else {
        return;
    }

    const uint8_t *found = (const uint8_t *)0;
    for (uint16_t i = 0U; i < count; i++) {
        const uint8_t *entry = table + (uint32_t)i * stride;
        if (entry[0] == gbk[0] && entry[1] == gbk[1]) {
            found = entry + 2U;
            break;
        }
    }
    if (found == (const uint8_t *)0) {
        return;
    }

    /* 2bpp LSB-first row-major anti-aliased glyph */
    uint16_t total_px = (uint16_t)((uint16_t)size * (uint16_t)size);
    uint16_t byte_len = (uint16_t)(stride - 2U);
    uint16_t pix = 0U;
    uint16_t color = 0U;

    for (uint16_t b = 0U; b < byte_len && pix < total_px; b++) {
        uint8_t byte_val = found[b];
        for (uint8_t shift = 0U; shift < 8U && pix < total_px; shift = (uint8_t)(shift + 2U)) {
            uint8_t val = (uint8_t)((byte_val >> shift) & 0x03U);
            uint16_t px = (uint16_t)(x + (uint16_t)(pix % size));
            uint16_t py = (uint16_t)(y + (uint16_t)(pix / size));

            if (val == 3U) {
                color = fg;
                LCD_FastDrawPoint(px, py, color);
            } else if (val == 0U) {
                if (mode == 0U) {
                    LCD_FastDrawPoint(px, py, bg);
                } else if (mode == 3U) {
                    LCD_FastDrawPoint(px, py, LCD_ReadPicPixel(px, py));
                } else if (mode != 1U) {
                    LCD_FastDrawPoint(px, py, color);
                }
            } else {
                uint16_t cur_bg = (mode == 3U) ? LCD_ReadPicPixel(px, py) : bg;
                color = LCD_Blend565(cur_bg, fg, (uint8_t)(val << 3));
                LCD_FastDrawPoint(px, py, color);
            }
            pix++;
        }
    }
}

/**
 * @brief Public GBK Chinese character draw wrapper.
 */
void LCD_DrawGBKChar(uint16_t x, uint16_t y, const uint8_t *gbk,
                     uint16_t fg, uint16_t bg, uint8_t size, uint8_t mode)
{
    LCD_DrawGBKChar_Clipped(x, y, (uint16_t)(LCD_WIDTH - 1U),
                            (uint16_t)(LCD_HEIGHT - 1U),
                            fg, bg, size, gbk, mode);
}

/**
 * @brief Draw string with line wrapping inside bounding box (x, y, max_w, max_h).
 * Matches stock 0x0802A7D4.
 */
void LCD_ShowString_big(const char *str, uint16_t x, uint16_t y,
                        uint16_t max_w, uint16_t max_h, uint8_t size,
                        uint16_t fg, uint16_t bg, uint8_t mode)
{
    if ((uint32_t)max_w < ((uint32_t)size >> 1)) {
        return;
    }

    uint16_t x_end = (uint16_t)(x + max_w - 1U);
    uint16_t y_end = (uint16_t)(y + max_h - 1U);
    uint16_t cur_x = x;
    uint16_t cur_y = y;
    const uint8_t *p = (const uint8_t *)str;

    while (*p != 0U) {
        if (*p == '\r') {
            if (p[1] == '\n') {
                p += 2;
                cur_x = x;
                cur_y = (uint16_t)(cur_y + size);
                if (cur_y > y_end) {
                    break;
                }
                continue;
            }
            p++;
            cur_x = x;
            cur_y = (uint16_t)(cur_y + size);
        } else if (*p == '\n') {
            p++;
            cur_x = x;
            cur_y = (uint16_t)(cur_y + size);
        } else if (*p >= 0x81U && p[1] >= 0x40U) {
            if ((int32_t)(uint16_t)(x_end + 1U) < (int32_t)(uint16_t)(cur_x + size)) {
                cur_x = x;
                cur_y = (uint16_t)(cur_y + size);
            }
            LCD_DrawGBKChar_Clipped(cur_x, cur_y, x_end, y_end, fg, bg, size, p, mode);
            cur_x = (uint16_t)(cur_x + size);
            p += 2;
        } else {
            if ((int32_t)(uint16_t)(x_end + 1U) < (int32_t)(uint16_t)(cur_x + (size >> 1))) {
                cur_x = x;
                cur_y = (uint16_t)(cur_y + size);
            }
            cur_x = (uint16_t)(cur_x + LCD_DrawChar_Clipped(cur_x, cur_y, x_end, y_end,
                                                             fg, bg, size, *p, mode));
            p++;
        }
        if (cur_y > y_end) {
            break;
        }
    }
}

/**
 * @brief Draw centered string inside box (x, y, max_w, max_h), optionally clearing padding.
 * Matches stock 0x0802A118.
 */
void LCD_ShowString_std(const char *str, uint16_t x, uint16_t y,
                        uint16_t max_w, uint16_t max_h, uint8_t size,
                        uint16_t fg, uint16_t bg, uint8_t mode,
                        uint8_t clear_pad)
{
    if (str == (const char *)0) {
        return;
    }

    uint16_t raw_w = (uint16_t)((uint16_t)tc22_strlen(str) * (uint16_t)size);
    uint16_t str_w = (uint16_t)((int32_t)raw_w / 2);
    uint16_t draw_y = y;
    uint16_t x_off = 0U;

    if (size < max_h) {
        draw_y = (uint16_t)((int32_t)y + ((int32_t)(max_h - size) / 2) - 1);
    }
    if (max_w >= str_w) {
        x_off = (uint16_t)((int32_t)(max_w - str_w) / 2);
    }

    uint16_t draw_x = (uint16_t)(x + x_off);
    LCD_ShowString_big(str, draw_x, draw_y, max_w, max_h, size, fg, bg, mode);

    if (clear_pad != 0U) {
        uint16_t x_text_end = (uint16_t)(draw_x + str_w);
        if (mode == 3U) {
            LCD_DrawRGB565Tile(x, y, x_off, max_h);
            LCD_DrawRGB565Tile(x_text_end, y,
                               (uint16_t)((int32_t)max_w - (int32_t)x_off - (int32_t)str_w),
                               max_h);
        } else {
            uint16_t y_box_end = (uint16_t)(y + max_h);
            LCD_Fill(draw_x, y, x_text_end, draw_y, bg);
            LCD_Fill(draw_x, (uint16_t)(draw_y + size), x_text_end, y_box_end, bg);
            LCD_Fill(x, y, draw_x, y_box_end, bg);
            LCD_Fill(x_text_end, y, (uint16_t)(x + max_w), y_box_end, bg);
        }
    }
}
