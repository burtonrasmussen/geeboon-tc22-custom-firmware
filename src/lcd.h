/**
 * @file lcd.h
 * @brief ILI9341/ST7789 8-bit 8080 LCD primitives and 2D graphics API (v1.28 parity).
 */
#ifndef TC22_LCD_H
#define TC22_LCD_H

#include <stdint.h>

/* C runtime helpers */
extern void    *tc22_memcpy_impl(void *dst, const void *src, uint32_t n);
extern uint32_t tc22_strlen(const char *s);
extern int      tc22_sprintf(char *buf, const char *fmt, ...);
#define tc22_memcpy            tc22_memcpy_impl

/* Localization & tool state helpers */
extern const char *GetLangStringMeta(const uint8_t *meta);
extern const char *GetLangString(const char *cn, const char *en);
extern uint8_t     Tool_GetState(void);
#define GetToolState           Tool_GetState

/* Low-level bus & window primitives */
extern void LCD_WriteBus8(uint8_t b);
extern void LCD_WriteData8(uint8_t b);
extern void LCD_WriteData16(uint16_t val);
extern void LCD_WriteCmd8(uint8_t cmd);
extern void LCD_SetAddrWindow(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);

/* Basic 2D drawing primitives */
extern void LCD_Fill(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint16_t color);
extern void LCD_FastDrawPoint(uint16_t x, uint16_t y, uint16_t color);
extern void LCD_FillRectWH(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color);
#define LCD_FillRect           LCD_FillRectWH
extern void LCD_DrawPixelClipped(uint16_t clip_x0, uint16_t clip_y0,
                                 uint16_t clip_x1, uint16_t clip_y1,
                                 uint16_t px, uint16_t py, uint16_t color);
extern void LCD_DrawDot3x3(uint16_t x, uint16_t y, uint16_t color);
extern void LCD_DrawVLine(uint16_t x, uint16_t y, uint16_t h, uint16_t color);
extern void LCD_DrawHLine(uint16_t x, uint16_t y, uint16_t w, uint16_t color);
extern void LCD_DrawRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color);
extern void UI_DrawRoundRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                             uint16_t r, uint8_t filled, uint16_t color);
extern void LCD_DrawProgressBar(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                uint16_t fg, uint16_t bg, int32_t permille);
extern void LCD_DrawGraphBox(uint16_t x, uint16_t y, uint16_t h, uint16_t color);

/* Color, background picture & bitmap renderers */
extern uint16_t RGB888_to_RGB565(uint32_t rgb);
extern uint16_t LCD_Blend565(uint16_t bg, uint16_t fg, uint8_t alpha5);
extern uint16_t LCD_ReadPicPixel(uint16_t x, uint16_t y);
extern void     LCD_DrawRGB565Tile(uint16_t x, uint16_t y, uint16_t w, uint16_t h);
extern void     LCD_DrawRGB565Bitmap(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                     const uint8_t *be_pixels);
extern void     LCD_DrawRGB565Image(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                    const uint16_t *pixels);
extern void     LCD_DrawMonoBitmap(const uint8_t *buf, uint16_t x, uint16_t y,
                                   uint16_t w, uint16_t h, uint16_t fg, uint16_t bg,
                                   uint8_t mode);
extern void     LCD_DrawARGB1555Bitmap(const uint16_t *buf, uint16_t x, uint16_t y,
                                       uint16_t w, uint16_t h, uint16_t bg, uint8_t mode);
extern void     LCD_DrawNumFromFont(const uint8_t *buf, uint16_t x, uint16_t y,
                                    uint16_t w, uint16_t h, uint16_t num, uint8_t digits,
                                    uint16_t fg, uint16_t bg, uint8_t mode);
extern void     Bitmap_ReadDimensions(const uint8_t *hdr, uint16_t *w, uint16_t *h);
extern void     LCD_DrawHeaderBitmap(const uint8_t *hdr, uint16_t x, uint16_t y,
                                     uint16_t fg, uint16_t bg, uint8_t mode);
extern void     LCD_DrawBitmapBpp(const uint8_t *buf, uint8_t bpp, uint16_t x, uint16_t y,
                                  uint16_t w, uint16_t h, uint16_t fg, uint16_t bg,
                                  uint8_t transparent);

/* Text & font renderers */
extern uint16_t LCD_DrawChar(uint16_t x, uint16_t y, uint8_t ch,
                             uint16_t fg, uint16_t bg, uint8_t size, uint8_t mode);
extern void     LCD_DrawGBKChar(uint16_t x, uint16_t y, const uint8_t *gbk,
                                uint16_t fg, uint16_t bg, uint8_t size, uint8_t mode);
extern void     LCD_ShowString_std(const char *str, uint16_t x, uint16_t y,
                                   uint16_t max_w, uint16_t max_h, uint8_t size,
                                   uint16_t fg, uint16_t bg, uint8_t mode,
                                   uint8_t clear_pad);
extern void     LCD_ShowString_big(const char *str, uint16_t x, uint16_t y,
                                   uint16_t max_w, uint16_t max_h, uint8_t size,
                                   uint16_t fg, uint16_t bg, uint8_t mode);

#endif /* TC22_LCD_H */
