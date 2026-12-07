/**
 * @file ui_menu.c
 * @brief Decompiled 1-for-1 Settings Menu tree, Parameter Dialogs, Calibration,
 *        and About screen for Geeboon TC22 stock firmware v1.28.
 *
 * Addresses:
 *   - 0x0802A998: Menu_ReturnToParent
 *   - 0x0802A9E6: Menu_EnterPage
 *   - 0x0802AA20: Menu_FindPrevVisible
 *   - 0x0802AA62: Menu_FindNextVisible
 *   - 0x0802AAA4: Menu_ListDraw
 *   - 0x0802AC0E: Menu_ScrollUp
 *   - 0x0802AC38: Menu_ScrollDown
 *   - 0x0802AC90: Menu_ListKeyHandler
 *   - 0x0802DF38: Menu_ExitToHome
 *   - 0x0802DF3C: Menu_EnterRoot
 *   - 0x0802DF46: Menu_ProcessKeys
 *   - 0x0802DF64: UI_MenuClearBg
 *   - 0x0802DF80: UI_MenuDrawHeader
 *   - 0x0802DFAE: Menu_DrawScrollbar
 *   - 0x0802E028: Menu_DrawRow
 *   - 0x0802E2A8: UI_DrawDialogTitle
 *   - 0x0802E2E4: UI_DrawDialogChoiceText
 *   - 0x0802E330: UI_DrawDialogValue
 *   - 0x0803515C: k_menu_root_icons (5 x 47x36 1bpp root icons)
 *   - 0x080355F4..0x08036210: Station / Tools / TempLevel / PID / Cal callbacks
 *   - 0x08037238..0x080378FA: UI_About, DTC, Restore, ChangeTheme, OnOff, YesNo
 */

#pragma GCC optimize("Os")
#include "tc22_hw.h"
#include "lcd.h"
#include "tip_ctrl.h"
#include "tip_wizard.h"

/* -------------------------------------------------------------------------- */
/* Fixed-Address Stock SRAM Structures                                        */
/* -------------------------------------------------------------------------- */

typedef struct menu_item_s menu_item_t;
typedef struct menu_page_s menu_page_t;

typedef struct {
    uint16_t w;
    uint16_t h;
    void   (*fn)(uint8_t idx, uint16_t x, uint16_t y, uint16_t fg, uint16_t bg, uint8_t mode);
} menu_aux_t;

struct menu_item_s {
    uint8_t (*vis)(void);                                       /* +0x00 */
    const char *cn;                                             /* +0x04 */
    const char *en;                                             /* +0x08 */
    char      unit[8];                                          /* +0x0C */
    void    (*click_cb)(void *a0, void *a1, menu_item_t *item); /* +0x14 */
    void     *a0;                                               /* +0x18 */
    void     *a1;                                               /* +0x1C */
    uint8_t   param[4];                                         /* +0x20 */
};

struct menu_page_s {
    uint8_t           sel;                                      /* +0x00 */
    uint8_t           top;                                      /* +0x01 */
    uint16_t          pad_02;                                   /* +0x02 */
    menu_item_t      *items;                                    /* +0x04 */
    uint8_t           cnt;                                      /* +0x08 */
    uint8_t           row_h;                                    /* +0x09 */
    uint16_t          pad_0a;                                   /* +0x0A */
    const menu_aux_t *aux;                                      /* +0x0C */
    void            (*long_cb)(void *la0, void *la1, void *la2);/* +0x10 */
    void             *la0;                                      /* +0x14 */
    void             *la1;                                      /* +0x18 */
    void             *la2;                                      /* +0x1C */
};

typedef struct {
    uint8_t      dirty;                                         /* +0x00: 2=clear+full, 1=redraw, 0=idle */
    uint8_t      pad_01[3];                                     /* +0x01 */
    menu_page_t *page;                                          /* +0x04 */
    const char  *tool_names[6];                                 /* +0x08 */
    char         lang_err[4];                                   /* +0x20 */
} menu_mgr_t;

typedef struct menu_dlg_s {
    const char *title;                                          /* +0x00 */
    int32_t     val;                                            /* +0x04 */
    int32_t     max_val;                                        /* +0x08 */
    int32_t     min_val;                                        /* +0x0C */
    uint8_t     step;                                           /* +0x10 */
    uint8_t     pad_11[3];                                      /* +0x11 */
    void      (*draw_cb)(int32_t *val_ptr, menu_item_t *item);  /* +0x14 */
    void      (*long_cb)(int32_t *val_ptr, menu_item_t *item);  /* +0x18 */
    uint8_t     dirty;                                          /* +0x1C */
    uint8_t     pad_1d[3];                                      /* +0x1D */
    void      (*ok_cb)(int32_t val, menu_item_t *item);         /* +0x20 */
    menu_item_t *item;                                          /* +0x24 */
    uint32_t    last_tick;                                      /* +0x28 */
} menu_dlg_t;

typedef void (*dlg_init_fn_t)(menu_dlg_t *dlg, menu_item_t *item);
typedef void (*dlg_ok_fn_t)(int32_t val, menu_item_t *item);

_Static_assert(sizeof(menu_aux_t)  == 0x08U, "menu_aux_t size mismatch");
_Static_assert(sizeof(menu_item_t) == 0x24U, "menu_item_t size mismatch");
_Static_assert(sizeof(menu_page_t) == 0x20U, "menu_page_t size mismatch");
_Static_assert(sizeof(menu_mgr_t)  == 0x24U, "menu_mgr_t size mismatch");
_Static_assert(sizeof(menu_dlg_t)  == 0x2CU, "menu_dlg_t size mismatch");

/* Key event layout matching Input_ReadKeyEvent */
typedef struct {
    uint8_t pressed;
    uint8_t flags;
} menu_key_ev_t;

/* Fixed SRAM placements matching stock firmware v1.28 */
#define g_dtc_items         ((menu_item_t *)0x2000020CU)        /* [5]  -> 0x200002BF */
#define g_page_dtc          (*(menu_page_t *)0x200002C0U)       /*      -> 0x200002DF */
#define g_sys_cfg_u8        ((volatile uint8_t  *)0x20000430U)
#define g_sys_cfg_u16       ((volatile uint16_t *)0x20000430U)
#define g_boot_ver          (*(const volatile uint16_t *)0x20000560U)
#define g_hw_ver            (*(const volatile uint16_t *)0x20000562U)
#define g_boot_max_pwr      (*(const volatile uint16_t *)0x20000564U)
#define g_factory_flag      (*(const volatile uint8_t  *)0x20000569U)
#define g_hw_flag_b         (*(const volatile uint8_t  *)0x2000056BU)
#define g_boot_name         (*(const char * const volatile *)0x2000056CU)
#define g_no_fan_flag       (*(const volatile uint8_t  *)0x20000572U)
#define g_cal_override_raw  (*(volatile uint16_t *)0x20000EA6U)
#define g_menu_aux          (*(menu_aux_t *)0x2000163CU)        /*      -> 0x20001643 */
#define g_root_items        ((menu_item_t *)0x20001644U)        /* [5]  -> 0x200016F7 */
#define g_page_root         (*(menu_page_t *)0x200016F8U)       /*      -> 0x20001717 */
#define g_lang_names        ((const char **)0x2000171CU)        /* [2]  -> 0x20001723 */
#define g_station_items     ((menu_item_t *)0x20001724U)        /* [15] -> 0x2000193F */
#define g_page_station      (*(menu_page_t *)0x20001940U)       /*      -> 0x2000195F */
#define g_cal_items         ((menu_item_t *)0x20001974U)        /* [4]  -> 0x20001A03 */
#define g_page_cal          (*(menu_page_t *)0x20001A04U)       /*      -> 0x20001A23 */
#define g_pid_items         ((menu_item_t *)0x20001A94U)        /* [6]  -> 0x20001B6B */
#define g_page_pid          (*(menu_page_t *)0x20001B6CU)       /*      -> 0x20001B8B */
#define g_temp_level_items  ((menu_item_t *)0x20001B8CU)        /* [4]  -> 0x20001C1B */
#define g_page_temp_level   (*(menu_page_t *)0x20001C1CU)       /*      -> 0x20001C3B */
#define g_tools_items       ((menu_item_t *)0x20001C3CU)        /* [11] -> 0x20001DC7 */
#define g_page_tools        (*(menu_page_t *)0x20001DC8U)       /*      -> 0x20001DE7 */
#define g_menu              (*(menu_mgr_t  *)0x20001DE8U)       /*      -> 0x20001E0B */
#define g_hdvalve_raw       (*(const volatile int16_t *)0x20001E18U)
#define g_dialog            (*(menu_dlg_t  *)0x20003A80U)       /*      -> 0x20003AAB */
#define g_menu_key_cb       (*(void (**)(void))0x20003AE8U)
#define g_menu_draw_cb      (*(void (**)(uint32_t))0x20003AECU)

/* v1.33 extended Tool Settings list & Tip Profiles page in V133RAM */
static menu_item_t g_tools_items_ext[12] __attribute__((section(".v133_bss")));
static menu_item_t g_tip_items[6]        __attribute__((section(".v133_bss")));
static menu_page_t g_page_tips           __attribute__((section(".v133_bss")));

/* External C runtime / system helpers */
extern void     Input_ReadKeyEvent(void *ev);
extern uint16_t Thermocouple_GetTargetTemp(void);
extern void     Backlight_SetLevel(uint8_t level);
extern void     Settings_ResetDefaults(void);
extern void     Flash_SaveIfDirty(void);
extern void     Flash_MarkDirty(void);
extern void     UI_SelectTheme(void);
extern void     UI_CycleTheme(void);
extern void     UI_EnterPinChangeDialog(void);

/* -------------------------------------------------------------------------- */
/* Stock Root Menu 47x36 1bpp Icon Bank (0x0803515C, 5 icons * 235 bytes)     */
/* -------------------------------------------------------------------------- */
static const uint8_t k_menu_root_icons[1175U] = {
    0x3FU, 0xFFU, 0xFFU, 0xFFU, 0xC0U, 0x7FU, 0xFFU, 0xFFU, 0xFFU, 0xE0U, 0xE0U, 0x00U, 0x00U, 0x00U, 0x70U, 0xDFU,
    0xFFU, 0xFEU, 0x00U, 0x30U, 0xDFU, 0xFFU, 0xFEU, 0x00U, 0x30U, 0xD8U, 0x00U, 0x06U, 0x00U, 0x30U, 0xD8U, 0x00U,
    0x06U, 0x00U, 0x30U, 0xD8U, 0x00U, 0x06U, 0x00U, 0x30U, 0xD8U, 0x00U, 0x06U, 0x00U, 0x30U, 0xD8U, 0x00U, 0x06U,
    0x00U, 0x30U, 0xD8U, 0x00U, 0x06U, 0x00U, 0x30U, 0xD8U, 0x00U, 0x06U, 0x00U, 0x30U, 0xD8U, 0x00U, 0x06U, 0x00U,
    0x30U, 0xD8U, 0x00U, 0x06U, 0x00U, 0x30U, 0xD8U, 0x00U, 0x06U, 0x00U, 0x30U, 0xD8U, 0x00U, 0x06U, 0x00U, 0x30U,
    0xD8U, 0x00U, 0x06U, 0x00U, 0x30U, 0xD8U, 0x01U, 0xFEU, 0x00U, 0x30U, 0xD8U, 0x01U, 0xFFU, 0x00U, 0x30U, 0xD8U,
    0x01U, 0x83U, 0x00U, 0x30U, 0xD8U, 0x03U, 0x83U, 0x80U, 0x30U, 0xD8U, 0x7FU, 0x03U, 0xFCU, 0x30U, 0xD8U, 0xFEU,
    0x00U, 0xFEU, 0x30U, 0xD8U, 0xC0U, 0x00U, 0x06U, 0x30U, 0xD9U, 0xC0U, 0x00U, 0x07U, 0x30U, 0xD9U, 0x80U, 0x7CU,
    0x03U, 0xB0U, 0xDBU, 0x81U, 0xFFU, 0x03U, 0xB0U, 0xDBU, 0x81U, 0xC7U, 0x07U, 0xB0U, 0xD9U, 0xC3U, 0x87U, 0x87U,
    0x30U, 0xD8U, 0xC3U, 0x07U, 0x8EU, 0x30U, 0xD8U, 0xC3U, 0x07U, 0x8EU, 0x30U, 0xD9U, 0xC3U, 0x07U, 0x86U, 0x30U,
    0xD9U, 0xC3U, 0x87U, 0x87U, 0x30U, 0xDBU, 0x81U, 0xC7U, 0x03U, 0xB0U, 0xDBU, 0x01U, 0xFFU, 0x03U, 0xB0U, 0xDFU,
    0x80U, 0x7CU, 0x03U, 0x30U, 0xDFU, 0xC0U, 0x00U, 0x07U, 0x30U, 0xC0U, 0xD8U, 0x00U, 0x06U, 0x30U, 0xC0U, 0xFEU,
    0x00U, 0xFEU, 0x30U, 0xC0U, 0x7FU, 0x01U, 0xFCU, 0x30U, 0xC0U, 0x03U, 0x83U, 0xC0U, 0x30U, 0xC0U, 0x01U, 0x83U,
    0x00U, 0x30U, 0xC0U, 0x01U, 0xFFU, 0x00U, 0x30U, 0xC0U, 0x01U, 0xFFU, 0x00U, 0x30U, 0xE0U, 0x00U, 0x00U, 0x00U,
    0x70U, 0x7FU, 0xFFU, 0xFFU, 0xFFU, 0xE0U, 0x3FU, 0xFFU, 0xFFU, 0xFFU, 0xC0U, 0x3FU, 0xFFU, 0xFFU, 0xFFU, 0xC0U,
    0x7FU, 0xFFU, 0xFFU, 0xFFU, 0xE0U, 0xE0U, 0x00U, 0x00U, 0x00U, 0x70U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U,
    0x00U, 0x00U, 0x1CU, 0x30U, 0xC0U, 0x00U, 0x00U, 0x3CU, 0x30U, 0xC0U, 0x00U, 0x00U, 0x78U, 0x30U, 0xC0U, 0x00U,
    0x00U, 0xF0U, 0x30U, 0xC0U, 0x00U, 0x01U, 0xE0U, 0x30U, 0xC0U, 0x00U, 0x03U, 0xC0U, 0x30U, 0xC0U, 0x00U, 0xC7U,
    0x80U, 0x30U, 0xC0U, 0x01U, 0xEFU, 0x00U, 0x30U, 0xC0U, 0x00U, 0xFEU, 0x00U, 0x30U, 0xC0U, 0x00U, 0xFCU, 0x00U,
    0x30U, 0xC0U, 0x01U, 0xFCU, 0x00U, 0x30U, 0xC0U, 0x03U, 0xFEU, 0x00U, 0x30U, 0xC0U, 0x07U, 0xFFU, 0x00U, 0x30U,
    0xC0U, 0x0FU, 0xFEU, 0x00U, 0x30U, 0xC0U, 0x1FU, 0xFFU, 0x00U, 0x30U, 0xC0U, 0x3FU, 0x83U, 0x00U, 0x30U, 0xC0U,
    0x7FU, 0x83U, 0x80U, 0x30U, 0xC0U, 0xFFU, 0x03U, 0xFCU, 0x30U, 0xC1U, 0xFEU, 0x00U, 0xFEU, 0x30U, 0xC3U, 0xC0U,
    0x00U, 0x06U, 0x30U, 0xC7U, 0xC0U, 0x00U, 0x07U, 0x30U, 0xCFU, 0x80U, 0x7CU, 0x03U, 0xB0U, 0xDFU, 0x81U, 0xFFU,
    0x03U, 0xB0U, 0xDFU, 0x81U, 0xC7U, 0x07U, 0xB0U, 0xDFU, 0xC3U, 0x83U, 0x87U, 0x30U, 0xCFU, 0xC3U, 0x01U, 0x8EU,
    0x30U, 0xC0U, 0xC3U, 0x01U, 0x8EU, 0x30U, 0xC1U, 0xC3U, 0x01U, 0x86U, 0x30U, 0xC1U, 0xC3U, 0x83U, 0x87U, 0x30U,
    0xC3U, 0x81U, 0xC7U, 0x03U, 0xB0U, 0xC3U, 0x01U, 0xFFU, 0x03U, 0xB0U, 0xC3U, 0x80U, 0x7CU, 0x03U, 0x30U, 0xC1U,
    0xC0U, 0x00U, 0x07U, 0x30U, 0xC0U, 0xD8U, 0x00U, 0x06U, 0x30U, 0xC0U, 0xFEU, 0x00U, 0xFEU, 0x30U, 0xC0U, 0x7FU,
    0x01U, 0xFCU, 0x30U, 0xC0U, 0x03U, 0x83U, 0xC0U, 0x30U, 0xC0U, 0x01U, 0x83U, 0x00U, 0x30U, 0xC0U, 0x01U, 0xFFU,
    0x00U, 0x30U, 0xC0U, 0x01U, 0xFFU, 0x00U, 0x30U, 0xE0U, 0x00U, 0x00U, 0x00U, 0x70U, 0x7FU, 0xFFU, 0xFFU, 0xFFU,
    0xE0U, 0x3FU, 0xFFU, 0xFFU, 0xFFU, 0xC0U, 0x3FU, 0xFFU, 0xFFU, 0xFFU, 0xC0U, 0x7FU, 0xFFU, 0xFFU, 0xFFU, 0xE0U,
    0xE0U, 0x00U, 0x00U, 0x00U, 0x70U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xCFU, 0xFFU, 0xFFU, 0xFEU, 0x30U, 0xCFU,
    0xFFU, 0xFFU, 0xFEU, 0x30U, 0xCFU, 0xFFU, 0xFFU, 0xFEU, 0x30U, 0xC0U, 0x00U, 0x1EU, 0x0EU, 0x30U, 0xC0U, 0x00U,
    0x3CU, 0x0EU, 0x30U, 0xC0U, 0x00U, 0x7CU, 0x0EU, 0x30U, 0xC0U, 0x00U, 0xF8U, 0x0EU, 0x30U, 0xC0U, 0x00U, 0xF0U,
    0x0EU, 0x30U, 0xC0U, 0x01U, 0xE0U, 0x0EU, 0x30U, 0xC0U, 0x03U, 0xE0U, 0x0EU, 0x30U, 0xC0U, 0x07U, 0xC0U, 0x0EU,
    0x30U, 0xC0U, 0x07U, 0x80U, 0x0EU, 0x30U, 0xC0U, 0x0FU, 0x00U, 0x0EU, 0x30U, 0xC0U, 0x1FU, 0x00U, 0x0EU, 0x30U,
    0xC0U, 0x1FU, 0x00U, 0x0EU, 0x30U, 0xC0U, 0x1FU, 0x80U, 0x0EU, 0x30U, 0xC0U, 0x0FU, 0xE0U, 0x0EU, 0x30U, 0xC0U,
    0x03U, 0xF8U, 0x0EU, 0x30U, 0xC0U, 0x01U, 0xFCU, 0x0EU, 0x30U, 0xC0U, 0x00U, 0x7FU, 0x0EU, 0x30U, 0xC0U, 0x00U,
    0x1FU, 0x8EU, 0x30U, 0xC0U, 0x00U, 0x0FU, 0x8EU, 0x30U, 0xC0U, 0x00U, 0x0FU, 0x8EU, 0x30U, 0xC0U, 0x00U, 0x1FU,
    0x0EU, 0x30U, 0xC0U, 0x00U, 0x3EU, 0x0EU, 0x30U, 0xC0U, 0x00U, 0x7CU, 0x0EU, 0x30U, 0xC0U, 0x00U, 0xF8U, 0x0EU,
    0x30U, 0xC0U, 0x01U, 0xF0U, 0x0EU, 0x30U, 0xC0U, 0x03U, 0xE0U, 0x0EU, 0x30U, 0xC0U, 0x07U, 0xC0U, 0x0EU, 0x30U,
    0xC0U, 0x0FU, 0x80U, 0x0EU, 0x30U, 0xC0U, 0x1FU, 0x00U, 0x0EU, 0x30U, 0xC0U, 0x3EU, 0x00U, 0x0EU, 0x30U, 0xC0U,
    0x3EU, 0x00U, 0x0EU, 0x30U, 0xC0U, 0x3FU, 0x80U, 0x0EU, 0x30U, 0xC0U, 0x1FU, 0xC0U, 0x0EU, 0x30U, 0xC0U, 0x07U,
    0xC0U, 0x0EU, 0x30U, 0xC0U, 0x01U, 0xC0U, 0x0EU, 0x30U, 0xC0U, 0x00U, 0x00U, 0x0EU, 0x30U, 0xC0U, 0x00U, 0x00U,
    0x0EU, 0x30U, 0xE0U, 0x00U, 0x00U, 0x00U, 0x70U, 0x7FU, 0xFFU, 0xFFU, 0xFFU, 0xE0U, 0x3FU, 0xFFU, 0xFFU, 0xFFU,
    0xC0U, 0x3FU, 0xFFU, 0xFFU, 0xFFU, 0xC0U, 0x7FU, 0xFFU, 0xFFU, 0xFFU, 0xE0U, 0xE0U, 0x00U, 0x00U, 0x00U, 0x70U,
    0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U,
    0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U,
    0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U,
    0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x7FU, 0xFFU, 0xF0U,
    0x30U, 0xC0U, 0x7FU, 0xFFU, 0xF0U, 0x30U, 0xC0U, 0x7FU, 0xFFU, 0xF0U, 0x30U, 0xC0U, 0x7FU, 0xFFU, 0xF0U, 0x30U,
    0xC0U, 0x7FU, 0xFFU, 0xF0U, 0x30U, 0xC0U, 0x7FU, 0xFFU, 0xF0U, 0x30U, 0xC0U, 0x78U, 0x3CU, 0x00U, 0x30U, 0xC0U,
    0x78U, 0x3CU, 0x00U, 0x30U, 0xC0U, 0x78U, 0x3CU, 0x00U, 0x30U, 0xC0U, 0x78U, 0x3CU, 0x00U, 0x30U, 0xC0U, 0x7CU,
    0x7EU, 0x00U, 0x30U, 0xC0U, 0x7FU, 0xFFU, 0xF0U, 0x30U, 0xC0U, 0x3FU, 0xFFU, 0xF0U, 0x30U, 0xC0U, 0x3FU, 0xFFU,
    0xF0U, 0x30U, 0xC0U, 0x1FU, 0xEFU, 0xF0U, 0x30U, 0xC0U, 0x1FU, 0xCFU, 0xF0U, 0x30U, 0xC0U, 0x07U, 0x03U, 0xF0U,
    0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U,
    0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U,
    0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U,
    0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xE0U, 0x00U, 0x00U,
    0x00U, 0x70U, 0x7FU, 0xFFU, 0xFFU, 0xFFU, 0xE0U, 0x3FU, 0xFFU, 0xFFU, 0xFFU, 0xC0U, 0x3FU, 0xFFU, 0xFFU, 0xFFU,
    0xC0U, 0x7FU, 0xFFU, 0xFFU, 0xFFU, 0xE0U, 0xE0U, 0x00U, 0x00U, 0x00U, 0x70U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U,
    0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U,
    0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U,
    0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U,
    0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U,
    0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U,
    0xC0U, 0xF7U, 0xFFU, 0xE0U, 0x30U, 0xC0U, 0xF7U, 0xFFU, 0xE0U, 0x30U, 0xC0U, 0xF7U, 0xFFU, 0xE0U, 0x30U, 0xC0U,
    0xF7U, 0xFFU, 0xE0U, 0x30U, 0xC0U, 0xF7U, 0xFFU, 0xE0U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U,
    0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U,
    0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U,
    0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U,
    0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U,
    0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U,
    0xC0U, 0x00U, 0x00U, 0x00U, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x30U,
    0xE0U, 0x00U, 0x00U, 0x00U, 0x70U, 0x7FU, 0xFFU, 0xFFU, 0xFFU, 0xE0U, 0x3FU, 0xFFU, 0xFFU, 0xFFU, 0xC0U
};

static const uint16_t k_menu_icon_colors[6U] = {
    0x07FFU, 0xF800U, 0x07E0U, 0xFFE0U, 0xF81FU, 0x2B12U
};

static const char * const k_tool_names[6U] = {
    "T12", "C245", "C210", "C470", "C115", "NC"
};

/* Forward declarations */
void Menu_ListDraw(uint32_t tick);
void Menu_ListKeyHandler(void);
void UI_DialogDraw(uint32_t tick);
void UI_DialogKeyHandler(void);
void Menu_EnterPage(menu_page_t *page, uint8_t preserve_pos, void *unused);

/* -------------------------------------------------------------------------- */
/* Primitive Draw & Text Helpers                                              */
/* -------------------------------------------------------------------------- */

/* 0x0802DF64 */
static void UI_MenuClearBg(void)
{
    LCD_Fill(0U, 0U, 320U, 240U, 0x5516U);
}

/* 0x0802DF80 */
static void UI_MenuDrawHeader(const char *str)
{
    LCD_ShowString_std(str, 10U, 1U, 300U, 35U, 24U, 0xFFFFU, 0x5516U, 0U, 0U);
}

/* 0x080378C2 */
static void Menu_DrawRootIcon(uint8_t idx, uint16_t x, uint16_t y,
                              uint16_t fg, uint16_t bg, uint8_t mode)
{
    LCD_DrawNumFromFont(k_menu_root_icons, x, y, 47U, 36U, idx, 1U, fg, bg, mode);
}

/* 0x0802DFAE */
static void Menu_DrawScrollbar(uint8_t vis_cnt, uint8_t sel_vis_idx)
{
    int32_t th = 400 / (int32_t)vis_cnt;
    uint8_t thumb_h = (uint8_t)th;
    if (thumb_h < 15U) {
        thumb_h = 15U;
    }

    int32_t denom = (int32_t)vis_cnt - 1;
    int32_t travel = 197 - (int32_t)thumb_h;
    uint16_t thumb_y = (denom != 0)
        ? (uint16_t)((((int32_t)sel_vis_idx * travel) / denom) + 36)
        : 36U;

    LCD_DrawRect(298U, 35U, 11U, 200U, 0xFFFFU);
    LCD_FillRectWH(300U, thumb_y, 8U, thumb_h, 0xFFFFU);
    LCD_Fill(300U, 36U, 308U, (uint16_t)(thumb_y + 1U), 0x5516U);
    LCD_Fill(300U, (uint16_t)(thumb_y + thumb_h), 308U, 233U, 0x5516U);
}

/* 0x0802E028 */
static void Menu_DrawRow(uint8_t idx, uint8_t vis_pos, const char *str,
                         uint8_t sel, uint8_t row_h, const menu_aux_t *aux)
{
    uint16_t y0 = (uint16_t)((uint16_t)vis_pos * (uint16_t)row_h + 35U);
    uint16_t icon_y = 0U;
    uint16_t x_pad = 0U;
    uint16_t icon_x_end = 12U;

    if (aux != (const menu_aux_t *)0) {
        icon_y = (uint16_t)((int32_t)y0 + ((int32_t)row_h - (int32_t)aux->h - 1) / 2);
        x_pad = (uint16_t)(aux->w + 4U);
        icon_x_end = (uint16_t)(aux->w + 12U);
    }

    uint16_t x_text = (uint16_t)(x_pad + 10U);
    int32_t  text_y = (int32_t)y0 + ((int32_t)row_h - 25) / 2;
    uint32_t len = tc22_strlen(str);
    uint16_t x_text_end = (uint16_t)(x_text + ((len * 24U) >> 1));
    uint16_t x_right = (uint16_t)(x_text + 283U - x_pad);
    uint16_t y_next_row = (uint16_t)(y0 + row_h);
    uint16_t y_row_end = (uint16_t)(y_next_row - 2U);
    uint16_t bg = (sel != 0U) ? 0x0000U : 0x3412U;

    LCD_Fill(x_text, y0, x_right, (uint16_t)text_y, bg);
    LCD_Fill(x_text, (uint16_t)(text_y + 24), x_right, y_row_end, bg);

    if (aux != (const menu_aux_t *)0) {
        uint16_t side_y1 = (sel != 0U) ? y_row_end : (uint16_t)(y_next_row - 1U);
        aux->fn(idx, 12U, icon_y, k_menu_icon_colors[idx], bg, 0U);
        LCD_Fill(10U, y0, 11U, side_y1, bg);
        LCD_Fill((uint16_t)(x_pad + 8U), y0, (uint16_t)(x_pad + 10U), side_y1, bg);
        LCD_Fill(12U, y0, icon_x_end, (uint16_t)(icon_y - 1U), bg);
        LCD_Fill(12U, (uint16_t)(icon_y + aux->h), icon_x_end, y_row_end, bg);
    }

    LCD_ShowString_big(str, x_text, (uint16_t)text_y, 300U, 24U, 24U, 0xFFFFU, bg, 0U);
    LCD_Fill(x_text_end, (uint16_t)text_y, x_right, (uint16_t)(text_y + 23), bg);
    LCD_Fill(10U, (uint16_t)(y_next_row - 1U), x_right, (uint16_t)(y_next_row - 1U), 0x326BU);
}

/* 0x0802E2A8 */
static void UI_DrawDialogTitle(const char *str)
{
    LCD_Fill(10U, 35U, 310U, 200U, 0xFFFFU);
    LCD_ShowString_big(str, 10U, 5U, 300U, 24U, 24U, 0xFFFFU, 0x5516U, 0U);
}

/* 0x0802E2E4 */
static void UI_DrawDialogChoiceText(uint16_t x_off, uint16_t unused, const char *str)
{
    (void)unused;
    uint16_t x = (uint16_t)(x_off + 10U);
    uint32_t len = tc22_strlen(str);
    uint16_t x_end = (uint16_t)(x + ((len * 24U) >> 1));
    LCD_Fill(x_end, 35U, 235U, 60U, 0xFFFFU);
    LCD_ShowString_big(str, x, 37U, 300U, 24U, 24U, 0x0000U, 0xFFFFU, 0U);
}

/* 0x0802E330 */
static void UI_DrawDialogValue(int32_t val, const char *unit)
{
    char buf[16];
    int len = tc22_sprintf(buf, "%d%s", (int)val, unit);
    LCD_ShowString_big(buf, 10U, 37U, 300U, 32U, 32U, 0x0000U, 0xFFFFU, 0U);
    uint16_t x_clear = (uint16_t)(10U + ((uint32_t)(uint8_t)len << 4));
    LCD_Fill(x_clear, 35U, 300U, 67U, 0xFFFFU);
}

/* 0x080377D4 */
static void UI_DrawOnOff(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    const char *opts[2];
    opts[0] = GetLangString("\xB9\xD8\xB1\xD5", "Disable");
    opts[1] = GetLangString("\xBF\xAA\xC6\xF4", "Enable");
    UI_DrawDialogChoiceText(0U, 30U, opts[*val_ptr]);
}

/* 0x08037808 */
static void UI_DrawYesNo(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    const char *opts[2];
    opts[0] = GetLangString("\xC8\xA1\xCF\xFB", "No");
    opts[1] = GetLangString("\xC8\xB7\xB6\xA8", "Yes");
    UI_DrawDialogChoiceText(0U, 24U, opts[*val_ptr]);
}

/* -------------------------------------------------------------------------- */
/* Visibility & List Navigation Engine                                        */
/* -------------------------------------------------------------------------- */

/* 0x080378EA */
static uint8_t Menu_Vis_ToolConnected(void)
{
    return (g_tip_model_idx < 5U) ? 1U : 0U;
}

/* 0x080377CC */
static uint8_t Menu_Vis_FactoryFlag(void)
{
    return g_factory_flag;
}

/* 0x08035D28 */
static uint8_t Menu_Vis_NoFanFlag(void)
{
    return (g_no_fan_flag == 0U) ? 1U : 0U;
}

static uint8_t Menu_Vis_Hidden(void)
{
    return 0U;
}

/* 0x0802A998 */
static void Menu_ReturnToParent(void)
{
    g_menu.dirty = 2U;
    g_menu_key_cb = Menu_ListKeyHandler;
    g_menu_draw_cb = Menu_ListDraw;
}

/* 0x0802DF38 */
static void Menu_ExitToHome(void)
{
    UI_SelectTheme();
}

/* 0x0802A9E6 */
void Menu_EnterPage(menu_page_t *page, uint8_t preserve_pos, void *unused)
{
    (void)unused;
    g_menu.page = page;
    if (preserve_pos == 0U) {
        page->sel = 0U;
        page->top = 0U;
    }
    g_menu.dirty = 2U;
    g_menu_key_cb = Menu_ListKeyHandler;
    g_menu_draw_cb = Menu_ListDraw;
}

/* 0x0802DF3C */
void Menu_EnterRoot(uint8_t quick_mode)
{
    (void)quick_mode;
    Menu_EnterPage(&g_page_root, 0U, (void *)0);
}

/* 0x0802DF46 */
void Menu_ProcessKeys(void)
{
    if (g_menu_key_cb != (void (*)(void))0) {
        g_menu_key_cb();
    }
}

/* 0x0802AA20 */
static int8_t Menu_FindPrevVisible(uint8_t cur, uint8_t nth)
{
    menu_item_t *items = g_menu.page->items;
    uint8_t cnt = 0U;
    if (cur == 0U) {
        return 0;
    }
    while (cur != 0U) {
        cur = (uint8_t)(cur - 1U);
        if (items[cur].vis == (uint8_t (*)(void))0 || items[cur].vis() != 0U) {
            cnt = (uint8_t)(cnt + 1U);
        }
        if (cnt == nth) {
            return (int8_t)cur;
        }
    }
    return -1;
}

/* 0x0802AA62 */
static int8_t Menu_FindNextVisible(uint8_t cur, uint8_t nth)
{
    menu_item_t *items = g_menu.page->items;
    uint8_t cnt = 0U;
    while ((int32_t)cur < (int32_t)g_menu.page->cnt - 1) {
        cur = (uint8_t)(cur + 1U);
        if (items[cur].vis == (uint8_t (*)(void))0 || items[cur].vis() != 0U) {
            cnt = (uint8_t)(cnt + 1U);
        }
        if (cnt == nth) {
            return (int8_t)cur;
        }
    }
    return -1;
}

/* 0x0802AAA4 */
void Menu_ListDraw(uint32_t tick)
{
    (void)tick;
    menu_page_t *page = g_menu.page;
    uint8_t max_rows = (uint8_t)(200 / (int32_t)page->row_h);

    if (g_menu.dirty == 0U) {
        return;
    }
    if (g_menu.dirty == 2U) {
        UI_MenuClearBg();
    }
    g_menu.dirty = 0U;

    page = g_menu.page;
    menu_item_t *items = page->items;
    int32_t cur = (int8_t)page->top;
    uint8_t sel = page->sel;

    if (page->la0 == (void *)0) {
        UI_MenuDrawHeader(GetLangString("\xD6\xF7\xB2\xCB\xB5\xA5", "Home"));
    } else {
        menu_page_t *parent = (menu_page_t *)page->la0;
        menu_item_t *pitem = &parent->items[parent->sel];
        if (pitem->a0 == (void *)&g_page_tools) {
            char hdr_buf[40];
            tc22_sprintf(hdr_buf, "%s-%s",
                         GetLangStringMeta((const uint8_t *)pitem),
                         g_menu.tool_names[g_tip_model_idx]);
            UI_MenuDrawHeader(hdr_buf);
        } else {
            UI_MenuDrawHeader(GetLangStringMeta((const uint8_t *)pitem));
        }
    }

    page = g_menu.page;
    uint8_t sel_vis = sel;
    uint8_t vis_cnt = 0U;
    for (uint8_t i = 0U; i < page->cnt; i++) {
        menu_item_t *it = &page->items[i];
        if (it->vis == (uint8_t (*)(void))0 || it->vis() != 0U) {
            vis_cnt = (uint8_t)(vis_cnt + 1U);
        } else if ((int32_t)i < (int32_t)sel_vis) {
            sel_vis = (uint8_t)(sel_vis - 1U);
        }
    }
    Menu_DrawScrollbar(vis_cnt, sel_vis);

    uint8_t drawn = 0U;
    uint8_t vis_pos = 0U;
    while ((int32_t)drawn < (int32_t)max_rows) {
        if (items[cur].vis == (uint8_t (*)(void))0 || items[cur].vis() != 0U) {
            drawn = (uint8_t)(drawn + 1U);
        }
        menu_page_t *cur_page = g_menu.page;
        uint8_t is_sel = ((uint32_t)cur == (uint32_t)sel) ? 1U : 0U;
        const char *label = GetLangStringMeta((const uint8_t *)&cur_page->items[cur]);
        Menu_DrawRow((uint8_t)cur, vis_pos, label, is_sel, cur_page->row_h, cur_page->aux);
        cur = Menu_FindNextVisible((uint8_t)cur, 1U);
        vis_pos = (uint8_t)(vis_pos + 1U);
        if (cur == -1) {
            break;
        }
    }
}

/* 0x0802AC0E */
static void Menu_ScrollUp(void)
{
    menu_page_t *page = g_menu.page;
    uint8_t sel = page->sel;
    uint8_t top = page->top;
    int8_t prev = Menu_FindPrevVisible(sel, 1U);
    uint8_t prev_u = (uint8_t)prev;
    if (prev_u != sel) {
        if (prev_u > top) {
            prev_u = top;
        }
        page->sel = (uint8_t)prev;
        page->top = prev_u;
        g_menu.dirty = 1U;
    }
}

/* 0x0802AC38 */
static void Menu_ScrollDown(void)
{
    menu_page_t *page = g_menu.page;
    uint8_t sel = page->sel;
    uint8_t top = page->top;
    int32_t max_rows = 200 / (int32_t)page->row_h;
    int8_t next = Menu_FindNextVisible(sel, 1U);
    if (next != -1 && (uint8_t)next != sel) {
        int8_t last_vis = Menu_FindNextVisible(top, (uint8_t)(max_rows - 1));
        if (last_vis != -1 && (int32_t)last_vis < (int32_t)next) {
            top = (uint8_t)Menu_FindPrevVisible((uint8_t)next, (uint8_t)(max_rows - 1));
        }
        page->sel = (uint8_t)next;
        page->top = top;
        g_menu.dirty = 1U;
    }
}

/* 0x0802AC90 */
void Menu_ListKeyHandler(void)
{
    if (g_menu.dirty != 0U) {
        return;
    }

    menu_key_ev_t ev = { 0U, 0U };
    Input_ReadKeyEvent(&ev);

    if ((ev.flags & 0x20U) != 0U) {
        Menu_ScrollUp();
        return;
    }
    if ((ev.flags & 0x10U) != 0U) {
        Menu_ScrollDown();
        return;
    }
    if ((ev.flags & 0x01U) != 0U) {
        menu_page_t *page = g_menu.page;
        if (ev.pressed != 0U) {
            if (page->long_cb != (void (*)(void *, void *, void *))0) {
                page->long_cb(page->la0, page->la1, page->la2);
            }
        } else {
            menu_item_t *it = &page->items[page->sel];
            if (it->click_cb != (void (*)(void *, void *, menu_item_t *))0) {
                it->click_cb(it->a0, it->a1, it);
            }
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Parameter-Edit Dialog Engine                                               */
/* -------------------------------------------------------------------------- */

/* -------------------------------------------------------------------------- */
/* v1.31 in-dialog setting help                                               */
/*                                                                            */
/* menu_item_t / menu_page_t / menu_dlg_t must keep their exact stock sizes    */
/* (SRAM layout asserts above), so help text is selected read-only from the   */
/* item pointer plus the live value rather than stored in the descriptors.    */
/* The dialog's white box is 300 x 165; the value/choice area ends at y = 69,  */
/* so lines from y = 80 to 196 are free (About and Calibration draw custom    */
/* full-area content and return NULL here).                                   */
/* -------------------------------------------------------------------------- */

static const char *UI_DialogGetDesc(const menu_item_t *item, int32_t val)
{
    /* Map extended Tool Settings items back to stock g_tools_items[] indices */
    if (item >= &g_tools_items_ext[1] && item <= &g_tools_items_ext[10]) {
        uint32_t idx = (uint32_t)(item - &g_tools_items_ext[1]);
        item = &g_tools_items[(idx >= 9U) ? (idx + 1U) : idx];
    }

    if (item == &g_root_items[3]) {
        return (val == 0)
            ? "Cancel and keep all current\nsettings and tip calibration."
            : "Resets ALL settings AND tip\ncalibration to defaults & reboot!";
    }

    if (item == &g_station_items[0]) {
        return "Highest temperature the encoder\ncan set for the active tip.";
    }
    if (item == &g_station_items[1]) {
        return "Lowest temperature the encoder\ncan set for the active tip.";
    }
    if (item == &g_station_items[2]) {
        return "Degrees added or removed per\nencoder detent.";
    }
    if (item == &g_station_items[3]) {
        return "Low-voltage cutoff for the\n"
               "station's internal DC supply\n"
               "(not wall voltage). Below it,\n"
               "heating stops with a voltage\n"
               "error. Leave at the default;\n"
               "adjust only for a DC supply.";
    }
    if (item == &g_station_items[4]) {
        return (val == 0)
            ? "Classic numeric display with\nlarge setpoint & tool icon.\nPress knob x2 for fast switch."
            : "Decluttered Temp (C) & Power (W)\nheader with 28s live graph.\nPress knob x2 for fast switch.";
    }
    if (item == &g_station_items[5]) {
        return (val == 0)
            ? "Stay in shutdown until you press\nthe rotary knob to wake."
            : "Auto-wake when lifted from stand\n(Stand Sensor mode) or on knob press.";
    }
    if (item == &g_station_items[6]) {
        return "Beep volume for knob, buttons\nand alarms (0 = silent).";
    }
    if (item == &g_station_items[7]) {
        return "Display backlight level\n(1 = dim, 10 = brightest).";
    }
    if (item == &g_station_items[8]) {
        return (val == 0)
            ? "Heater starts immediately on power-\nup or tip swap. Use caution!"
            : "Blocks heating on power-up or tip\nswap until docked on stand once.";
    }
    if (item == &g_station_items[9]) {
        return "Menu and status display language.";
    }
    if (item == &g_station_items[10]) {
        return (val == 0)
            ? "Encoder & preset buttons can\nadjust target temperature freely."
            : "Locks target temp & presets to\nprevent accidental changes.";
    }
    if (item == &g_station_items[11]) {
        return (val == 0)
            ? "Settings menu opens immediately\non long press without a PIN."
            : "Requires 4-digit PIN before\nentering the settings menu.";
    }
    if (item == &g_station_items[13]) {
        return "Shows extra factory debug values\non every screen.";
    }
    if (item == &g_station_items[14]) {
        if (val == 0) {
            return "Shows unfiltered live tip reading\nwith no setpoint deadband.";
        }
        if (val == 1) {
            return "Snaps small -5..+2C ripples near\nsetpoint for steady readout.";
        }
        return "Wide -5..+10C smoothing window\nnear target temperature.";
    }

    if (item == &g_tools_items[0]) {
        return "Reduced tip temp held during\nsleep to prolong tip life.";
    }
    if (item == &g_tools_items[1]) {
        return "Idle seconds before sleeping\n(0 = immediate on Sleep Stand).";
    }
    if (item == &g_tools_items[2]) {
        return "Minutes in sleep before heater\nshuts down completely (0 = off).";
    }
    if (item == &g_tools_items[3]) {
        if (val == 1) {
            return "Sleeps when docked on stand.\nWakes immediately when lifted.";
        }
        return "Sleeps if active heating power\nstays below Sleep Power Min.";
    }
    if (item == &g_tools_items[4]) {
        return "Caps maximum wattage delivered\nto the current tip cartridge.";
    }
    if (item == &g_tools_items[6]) {
        return "Per-tip temp trim (-80..+80C),\nscaled 0 at room to 100% at 310C.";
    }
    if (item == &g_tools_items[10]) {
        return "Watts threshold for Power Drop\nsleep mode wake/idle detection.";
    }

    if (item == &g_temp_level_items[0] || item == &g_temp_level_items[1] ||
        item == &g_temp_level_items[2]) {
        return "One-click target temperature\nshown as a preset on Home.";
    }
    if (item == &g_temp_level_items[3]) {
        return (val == 0)
            ? "Rotating knob adjusts target\ntemperature step-by-step only."
            : "Enables 1-click Temp 1/2/3 preset\nbars on the main screen.";
    }

    if (item == &g_pid_items[0]) {
        return "Proportional gain. Higher values\nreact faster but may overshoot.";
    }
    if (item == &g_pid_items[1]) {
        return "Integral gain. Removes steady\noffset; too high causes hunting.";
    }
    if (item == &g_pid_items[2]) {
        return "Derivative gain. Damps overshoot\nbut amplifies sensor noise.";
    }
    if (item == &g_pid_items[3]) {
        /* v1.31 note: kept visible for stock parity, but inert. The clamp is
         * gated by g_pid.band_mode (PID +0x09), which stock v1.28 never sets.
         * When PID auto-tuning lands, add an explicit enable toggle here and
         * have the tuner drive band_mode/pid_band together. */
        return "Temperature band around setpoint\nwhere PID output is proportional.";
    }
    if (item == &g_pid_items[4]) {
        return "Maximum PID duty output limit\n(1000 = full power).";
    }
    if (item == &g_pid_items[5]) {
        return "PID loop and heater PWM update\nfrequency in Hz.";
    }

    if (item == &g_dtc_items[0]) {
        return (val == 0)
            ? "Holds constant setpoint temp\nregardless of soldering load."
            : "Load-proportional T2 boost:\nraises target by observer load\nand releases on lift-off.";
    }
    if (item == &g_dtc_items[1]) {
        return "Load wattage needed before\nDynamic Boost adds extra temp.";
    }
    if (item == &g_dtc_items[2]) {
        return "Minimum degC boost added\nwhen Dynamic Boost triggers.";
    }
    if (item == &g_dtc_items[3]) {
        return "Maximum degC boost added\nwhen Dynamic Boost triggers.";
    }
    if (item == &g_dtc_items[4]) {
        return "Extra degC added per Watt above\nTrigger Power (clamped Min..Max).";
    }
    if (item == &g_tip_items[1]) {
        return "Auto uses Stock PID until a tip\nis positively ID'd, then switches\nto its tuned DOB+FF model.";
    }
    if (item == &g_tip_items[2]) {
        return "Auto-ping cold tips (<=45C) or\nwatch docked cooling curve to\nidentify characterized tips.";
    }
    if (item == &g_tip_items[3]) {
        return "Turn: pick tip  Click: toggle\nLong press: done & exit.\nPer-tip load-proportional boost.";
    }
    if (item == &g_tip_items[5]) {
        return "Delete a single tip slot (higher\nslots shift down with no gaps)\nor delete all saved tips.";
    }

    return (const char *)0;
}

static const char *s_dlg_last_desc = (const char *)0;

/* 0x080376E0 */
static void UI_EnterDialogScreen(dlg_init_fn_t init_fn, dlg_ok_fn_t ok_cb, menu_item_t *item)
{
    g_dialog.item = item;
    init_fn(&g_dialog, item);
    g_dialog.ok_cb = ok_cb;
    g_dialog.item = item;
    g_dialog.dirty = 2U;
    s_dlg_last_desc = (const char *)0;
    g_menu_key_cb = UI_DialogKeyHandler;
    g_menu_draw_cb = UI_DialogDraw;
}

/* 0x0803770C */
void UI_DialogDraw(uint32_t tick)
{
    uint8_t opened = 0U;

    if (g_dialog.dirty == 0U) {
        if (tick < g_dialog.last_tick + 200U) {
            return;
        }
    } else if (g_dialog.dirty == 2U) {
        UI_MenuClearBg();
        UI_DrawDialogTitle(g_dialog.title);
        LCD_DrawHLine(16U, 75U, 288U, 0xC618U);
        opened = 1U;
    }
    g_dialog.dirty = 0U;
    g_dialog.last_tick = tick;

    if (g_dialog.draw_cb != (void (*)(int32_t *, menu_item_t *))0) {
        g_dialog.draw_cb(&g_dialog.val, g_dialog.item);
    } else {
        UI_DrawDialogValue(g_dialog.val, g_dialog.item->unit);
    }

    /* Draw the option-specific help once per change; the 200 ms refresh path
     * must not repaint it (flicker + 8080 bus load). About/Calibration return
     * NULL because their custom draw routines already use the full dialog. */
    const char *desc = UI_DialogGetDesc(g_dialog.item, g_dialog.val);
    if (desc == (const char *)0) {
        s_dlg_last_desc = (const char *)0;
    } else if (opened != 0U || desc != s_dlg_last_desc) {
        LCD_Fill(16U, 80U, 304U, 196U, 0xFFFFU);
        LCD_ShowString_big(desc, 16U, 82U, 288U, 112U, 16U, 0x3186U, 0xFFFFU, 0U);
        s_dlg_last_desc = desc;
    }
}

/* 0x08037758 */
void UI_DialogKeyHandler(void)
{
    menu_key_ev_t ev = { 0U, 0U };
    Input_ReadKeyEvent(&ev);

    if ((ev.flags & 0x20U) != 0U) {
        int32_t v = g_dialog.val - (int32_t)g_dialog.step;
        if (v < g_dialog.min_val) {
            v = g_dialog.min_val;
        }
        g_dialog.val = v;
        g_dialog.dirty = 1U;
        return;
    }
    if ((ev.flags & 0x10U) != 0U) {
        int32_t v = g_dialog.val + (int32_t)g_dialog.step;
        if (v > g_dialog.max_val) {
            v = g_dialog.max_val;
        }
        g_dialog.val = v;
        g_dialog.dirty = 1U;
        return;
    }
    if ((ev.flags & 0x01U) != 0U) {
        if (ev.pressed != 0U) {
            if (g_dialog.long_cb != (void (*)(int32_t *, menu_item_t *))0) {
                g_dialog.long_cb(&g_dialog.val, g_dialog.item);
            }
        } else if (g_dialog.ok_cb != (void (*)(int32_t, menu_item_t *))0) {
            if (g_dialog.item == &g_tip_items[3]) {
                /* Tip Boost: short-click toggles in-place so user sees ON/OFF change;
                 * long-press exits back to Tip Profiles menu. */
                g_dialog.ok_cb(g_dialog.val, g_dialog.item);
                g_dialog.dirty = 1U;
                return;
            }
            g_dialog.ok_cb(g_dialog.val, g_dialog.item);
        }
        Menu_ReturnToParent();
    }
}

/* -------------------------------------------------------------------------- */
/* Click & Long-Press List Wrappers                                           */
/* -------------------------------------------------------------------------- */

static void Menu_Long_ExitToHome(void *la0, void *la1, void *la2)
{
    (void)la0;
    (void)la1;
    (void)la2;
    Menu_ExitToHome();
}

static void Menu_Long_EnterPage(void *la0, void *la1, void *la2)
{
    Menu_EnterPage((menu_page_t *)la0, (uint8_t)(uintptr_t)la1, la2);
}

static void Menu_Click_EnterPage(void *a0, void *a1, menu_item_t *item)
{
    (void)item;
    Menu_EnterPage((menu_page_t *)a0, (uint8_t)(uintptr_t)a1, (void *)0);
}

static void Menu_Click_EnterDialog(void *a0, void *a1, menu_item_t *item)
{
    UI_EnterDialogScreen((dlg_init_fn_t)a0, (dlg_ok_fn_t)a1, item);
}

/* -------------------------------------------------------------------------- */
/* Root Menu Actions: Change Theme (0x080378BE), Restore, About               */
/* -------------------------------------------------------------------------- */

/* 0x080378BE */
static void Dlg_ChangeThemeInit(menu_dlg_t *dlg, menu_item_t *item)
{
    (void)dlg;
    (void)item;
    UI_CycleTheme();
}

/* 0x08037874 */
static void Dlg_RestoreInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = 0;
    dlg->max_val = 1;
    dlg->min_val = 0;
    dlg->step = 1U;
    dlg->draw_cb = UI_DrawYesNo;
}

/* 0x08037892 */
static void Dlg_RestoreOk(int32_t val, menu_item_t *item)
{
    (void)item;
    if (val == 0) {
        return;
    }
    Settings_ResetDefaults();
    Flash_SaveIfDirty();
    __asm volatile ("dsb sy");
    *(volatile uint32_t *)0xE000ED0CU =
        (*(volatile uint32_t *)0xE000ED0CU & 0x700U) | 0x05FA0004U;
    __asm volatile ("dsb sy");
    for (;;) {}
}

/* 0x08037238 */
static void Dlg_AboutDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    char buf[48];
    uint8_t hw_flag2 = g_factory_flag;

    if (*val_ptr == 0) {
        uint8_t hw_b = g_hw_flag_b;
        *val_ptr = 1;
        LCD_Fill(0U, 26U, 320U, 240U, 0x0000U);

        if (hw_b == 0U || hw_flag2 != 0U) {
            LCD_DrawRGB565Bitmap(53U, 32U, 51U, 60U, (const uint8_t *)0x08000130U);
            LCD_DrawBitmapBpp((const uint8_t *)0x08001918U, 2U,
                              110U, 32U, 160U, 60U, 0xFFFFU, 0x0000U, 1U);
            LCD_ShowString_std("\xCE\xF7\xB0\xB2\xBC\xAB\xB2\xA9\xD0\xC7\xB5\xE7\xD7\xD3\xBF\xC6\xBC\xBC\xD3\xD0\xCF\xDE\xB9\xAB\xCB\xBE",
                               0U, 110U, 320U, 24U, 24U, 0xC618U, 0x0000U, 1U, 0U);
            LCD_ShowString_std("www.geeboon.com",
                               0U, 130U, 320U, 24U, 24U, 0xC618U, 0x0000U, 1U, 0U);
        } else if ((hw_b & 1U) != 0U) {
            uint16_t bw = 0U;
            uint16_t bh = 0U;
            Bitmap_ReadDimensions((const uint8_t *)0x08000130U, &bw, &bh);
            uint16_t bx = (uint16_t)((320 - (int32_t)bw) / 2);
            uint16_t by = (uint16_t)(30 + ((100 - (int32_t)bh) / 2));
            LCD_DrawHeaderBitmap((const uint8_t *)0x08000130U, bx, by, 0xDC40U, 0x0000U, 0U);
        }

        LCD_ShowString_big(g_boot_name, 60U, 0U, 200U, 24U, 24U, 0xFFFFU, 0xFFFFU, 1U);
        uint16_t bver = g_boot_ver;
        uint16_t hver = g_hw_ver;
        tc22_sprintf(buf, "BootVER:%d.%02d HardVER:%d.%02d AppVER:%d.%02d",
                     bver / 100U, bver % 100U,
                     hver / 100U, hver % 100U,
                     2, 0);
        LCD_ShowString_std(buf, 0U, 160U, 320U, 16U, 16U, 0xFFFFU, 0x0000U, 1U, 0U);
    }

    if (hw_flag2 != 0U) {
        tc22_sprintf(buf, "IDVALUE:0x%04X", (int)g_hdvalve_raw);
        LCD_ShowString_std(buf, 0U, 180U, 320U, 16U, 16U, 0xFFFFU, 0x0000U, 0U, 0U);
    }
}

/* 0x080373E6 */
static void Dlg_AboutInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = 0;
    dlg->min_val = 0;
    dlg->step = 0U;
    dlg->max_val = 1;
    dlg->draw_cb = Dlg_AboutDraw;
}

/* 0x08037404 */
static void Dlg_AboutOk(int32_t val, menu_item_t *item)
{
    (void)val;
    (void)item;
}

/* -------------------------------------------------------------------------- */
/* Station Menu Item Callbacks (0x080355F4..0x08035972)                       */
/* -------------------------------------------------------------------------- */

/* 0x080355F4 */
static void Dlg_Station_TempLimitInit(menu_dlg_t *dlg, menu_item_t *item)
{
    uint8_t idx = item->param[0];
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)g_sys_cfg_u16[2U + idx];
    dlg->max_val = (idx == 2U) ? 30 : 480;
    dlg->min_val = (idx == 2U) ? 1  : 80;
    dlg->step = (idx == 2U) ? 1U : (uint8_t)g_sys_cfg_u16[4U];
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x0803563C */
static void Dlg_Station_TempLimitOk(int32_t val, menu_item_t *item)
{
    g_sys_cfg_u16[2U + item->param[0]] = (uint16_t)val;
    Flash_MarkDirty();
}

/* 0x0803564C */
static void Dlg_Station_MinVoltInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)g_sys_cfg_u16[5U];
    dlg->max_val = 60;
    dlg->min_val = 5;
    dlg->step = 1U;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08035670 */
static void Dlg_Station_MinVoltOk(int32_t val, menu_item_t *item)
{
    (void)item;
    g_sys_cfg_u16[5U] = (uint16_t)val;
    Flash_MarkDirty();
}

/* 0x08035678 */
static void Dlg_Station_DispModeDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    const char *opts[3];
    opts[0] = GetLangString("\xCA\xB5\xCA\xB1", "Real-Time");
    opts[1] = GetLangString("\xD7\xD4\xC8\xBB", "Natural");
    opts[2] = GetLangString("\xCE\xC8\xB6\xA8", "Stable");
    UI_DrawDialogChoiceText(0U, 30U, opts[*val_ptr]);
}

/* 0x080356BA */
static void Dlg_Station_DispModeInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)g_sys_cfg_u8[0x0EU];
    dlg->max_val = 2;
    dlg->min_val = 0;
    dlg->step = 1U;
    dlg->draw_cb = Dlg_Station_DispModeDraw;
}

/* 0x080356DE */
static void Dlg_Station_DispModeOk(int32_t val, menu_item_t *item)
{
    (void)item;
    g_sys_cfg_u8[0x0EU] = (uint8_t)val;
    Flash_MarkDirty();
}

/* 0x080356E8 */
static void Dlg_Station_ThemeDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    const char *opts[2];
    opts[0] = GetLangString("\xB1\xEA\xD7\xBC", "Classic");
    opts[1] = GetLangString("\xC7\xFA\xCF\xDF\xCD\xBC\xB1\xED", "Graph");
    UI_DrawDialogChoiceText(4U, 30U, opts[*val_ptr]);
}

/* 0x0803571A */
static void Dlg_Station_ThemeInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)(g_sys_cfg_u8[0x10U] & 0x0FU);
    dlg->min_val = 0;
    dlg->max_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = Dlg_Station_ThemeDraw;
}

/* 0x08035740 */
static void Dlg_Station_ThemeOk(int32_t val, menu_item_t *item)
{
    (void)item;
    g_sys_cfg_u8[0x10U] = (uint8_t)((g_sys_cfg_u8[0x10U] & 0xF0U) | ((uint8_t)val & 0x0FU));
    Flash_MarkDirty();
}

/* 0x08035750 */
static void Dlg_Station_ShutWakeDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    const char *opts[2];
    opts[0] = GetLangString("\xB0\xB4\xC5\xA5\xBB\xBD\xD0\xD1", "Knob Only");
    opts[1] = GetLangString("\xCD\xCB\xB3\xF6\xD0\xDD\xC3\xDF", "Stand / Knob");
    UI_DrawDialogChoiceText(4U, 30U, opts[*val_ptr]);
}

/* 0x08035782 */
static void Dlg_Station_ShutWakeInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)((g_sys_cfg_u8[0x10U] >> 5) & 1U);
    dlg->min_val = 0;
    dlg->max_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = Dlg_Station_ShutWakeDraw;
}

/* 0x080357A8 */
static void Dlg_Station_ShutWakeOk(int32_t val, menu_item_t *item)
{
    (void)item;
    g_sys_cfg_u8[0x10U] = (uint8_t)((g_sys_cfg_u8[0x10U] & ~(1U << 5)) | (((uint8_t)val & 1U) << 5));
    Flash_MarkDirty();
}

/* 0x080357B6 */
static void Dlg_Station_LanguageDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    UI_DrawDialogChoiceText(4U, 30U, g_lang_names[*val_ptr]);
}

/* 0x080357C6 */
static void Dlg_Station_LanguageInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)g_sys_cfg_u8[0x12U];
    dlg->min_val = 0;
    dlg->max_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = Dlg_Station_LanguageDraw;
}

/* 0x080357E8 */
static void Dlg_Station_LanguageOk(int32_t val, menu_item_t *item)
{
    (void)item;
    g_sys_cfg_u8[0x12U] = (uint8_t)val;
    Flash_MarkDirty();
}

/* 0x080357F0 */
static void Dlg_Station_DebugInfInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)(g_sys_cfg_u8[0x12DU] & 1U);
    dlg->min_val = 0;
    dlg->max_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = UI_DrawOnOff;
}

/* 0x08035818 */
static void Dlg_Station_DebugInfOk(int32_t val, menu_item_t *item)
{
    (void)item;
    g_sys_cfg_u8[0x12DU] = (uint8_t)((g_sys_cfg_u8[0x12DU] & 0xFEU) | ((uint8_t)val & 1U));
    Flash_MarkDirty();
}

/* 0x0803582A */
static void Dlg_Station_BuzzerInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)(g_sys_cfg_u8[0x0FU] & 0x0FU);
    dlg->max_val = 10;
    dlg->min_val = 0;
    dlg->step = 1U;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08035850 */
static void Dlg_Station_BuzzerOk(int32_t val, menu_item_t *item)
{
    (void)item;
    g_sys_cfg_u8[0x0FU] = (uint8_t)((g_sys_cfg_u8[0x0FU] & 0xF0U) | ((uint8_t)val & 0x0FU));
    Flash_MarkDirty();
}

/* 0x0803585E */
static void Dlg_Station_BrightDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    Backlight_SetLevel((uint8_t)*val_ptr);
    UI_DrawDialogValue(*val_ptr, " ");
}

/* 0x08035874 */
static void Dlg_Station_BrightInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)(g_sys_cfg_u8[0x0FU] >> 4);
    dlg->max_val = 10;
    dlg->min_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = Dlg_Station_BrightDraw;
}

/* 0x08035898 */
static void Dlg_Station_BrightOk(int32_t val, menu_item_t *item)
{
    (void)item;
    g_sys_cfg_u8[0x0FU] = (uint8_t)((g_sys_cfg_u8[0x0FU] & 0x0FU) | (((uint8_t)val & 0x0FU) << 4));
    Backlight_SetLevel((uint8_t)val);
    Flash_MarkDirty();
}

/* 0x080358B8 */
static void Dlg_Station_TempLockInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)g_sys_cfg_u8[0x11U];
    dlg->min_val = 0;
    dlg->max_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = UI_DrawOnOff;
}

/* 0x080358DA */
static void Dlg_Station_TempLockOk(int32_t val, menu_item_t *item)
{
    (void)item;
    g_sys_cfg_u8[0x11U] = (uint8_t)val;
    Flash_MarkDirty();
}

/* 0x080358E2 */
static void Dlg_Station_PinEnableInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)((g_sys_cfg_u8[0x10U] >> 6) & 1U);
    dlg->min_val = 0;
    dlg->max_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = UI_DrawOnOff;
}

/* 0x08035908 */
static void Dlg_Station_PinEnableOk(int32_t val, menu_item_t *item)
{
    (void)item;
    g_sys_cfg_u8[0x10U] = (uint8_t)((g_sys_cfg_u8[0x10U] & ~(1U << 6)) | (((uint8_t)val & 1U) << 6));
    Flash_MarkDirty();
}

/* 0x08035916 */
static void Dlg_Station_ScaldInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)(g_sys_cfg_u8[0x10U] >> 7);
    dlg->min_val = 0;
    dlg->max_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = UI_DrawOnOff;
}

/* 0x0803593A */
static void Dlg_Station_ScaldOk(int32_t val, menu_item_t *item)
{
    (void)item;
    g_sys_cfg_u8[0x10U] = (uint8_t)((g_sys_cfg_u8[0x10U] & 0x7FU) | (((uint8_t)val & 1U) << 7));
    Flash_MarkDirty();
}

/* 0x08035970 */
static void Dlg_Station_PinChangeInit(menu_dlg_t *dlg, menu_item_t *item)
{
    (void)dlg;
    (void)item;
    UI_EnterPinChangeDialog();
}

/* -------------------------------------------------------------------------- */
/* Tools / TempLevel / PID / Calibration / DTC Callbacks                      */
/* -------------------------------------------------------------------------- */

static volatile uint8_t *Menu_GetPresetU8(void)
{
    return (volatile uint8_t *)(*(volatile tc22_preset_cfg_t * const *)0x200015D4U);
}

static volatile uint16_t *Menu_GetPresetU16(void)
{
    return (volatile uint16_t *)(*(volatile tc22_preset_cfg_t * const *)0x200015D4U);
}

/* v1.31: hide settings that have no effect in the active tool's current
 * mode/toggle state. The menu engine already supports per-item visibility
 * (Menu_FindNextVisible/Menu_ListDraw), so the stored item table and indices
 * stay identical to stock. */
static uint8_t Menu_Vis_PowerDropMode(void)
{
    /* Sleep Power Min is only read by the Power Drop (mode 2) state machine. */
    return (uint8_t)((Menu_GetPresetU8()[0x32U] >> 4) == 2U);
}

static uint8_t Menu_Vis_StandSleepMode(void)
{
    /* Shutdown Wake is consulted only for Stand Sensor (mode 1) shutdown. */
    return (uint8_t)((Menu_GetPresetU8()[0x32U] >> 4) == 1U);
}

static uint8_t Menu_Vis_DtcEnabled(void)
{
    /* Trigger/Min/Max/Ratio only apply when Dynamic Boost is enabled. */
    return (uint8_t)(Menu_GetPresetU8()[0x2EU] & 1U);
}

static uint8_t Menu_Vis_PresetsEnabled(void)
{
    /* Preset temperatures only apply when the preset bars are enabled and the
     * model actually exposes the preset feature (no fan flag). */
    return (uint8_t)(Menu_Vis_NoFanFlag() &&
                     ((Menu_GetPresetU8()[0x32U] >> 3) & 1U) != 0U);
}

/* 0x08035A00 */
static void Dlg_Tools_SleepTempInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)Menu_GetPresetU16()[1U];
    dlg->max_val = (int32_t)g_sys_cfg_u16[2U];
    dlg->min_val = 0;
    dlg->step = (uint8_t)g_sys_cfg_u16[4U];
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08035A28 */
static void Dlg_Tools_SleepTempOk(int32_t val, menu_item_t *item)
{
    (void)item;
    Menu_GetPresetU16()[1U] = (uint16_t)val;
    Flash_MarkDirty();
}

/* 0x08035A32 */
static void Dlg_Tools_OffsetTempInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    int8_t act = tip_ctrl_active_idx();
    dlg->val = (act >= 0)
             ? (int32_t)tip_ctrl_store()->profiles[act].temp_offset_c
             : (int32_t)(int8_t)Menu_GetPresetU8()[7U];
    dlg->max_val = 80;
    dlg->min_val = -80;
    dlg->step = 1U;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08035A5E */
static void Dlg_Tools_OffsetTempOk(int32_t val, menu_item_t *item)
{
    (void)item;
    int8_t act = tip_ctrl_active_idx();
    if (act >= 0) {
        tip_ctrl_store()->profiles[act].temp_offset_c = (int8_t)val;
        Menu_GetPresetU8()[7U] = (uint8_t)(int8_t)val;
        tip_ctrl_mark_dirty();
    } else {
        Menu_GetPresetU8()[7U] = (uint8_t)(int8_t)val;
        Flash_MarkDirty();
    }
}

/* 0x08035A68 */
static void Dlg_Tools_PdstValInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)Menu_GetPresetU8()[0x33U];
    dlg->max_val = 50;
    dlg->min_val = 2;
    dlg->step = 1U;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08035A90 */
static void Dlg_Tools_PdstValOk(int32_t val, menu_item_t *item)
{
    (void)item;
    Menu_GetPresetU8()[0x33U] = (uint8_t)val;
    Flash_MarkDirty();
}

/* 0x08035A9C */
static void Dlg_Tools_DelaySleepInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)Menu_GetPresetU16()[2U];
    dlg->max_val = 2000;
    dlg->min_val = 0;
    dlg->step = 5U;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08035AC2 */
static void Dlg_Tools_DelaySleepOk(int32_t val, menu_item_t *item)
{
    (void)item;
    Menu_GetPresetU16()[2U] = (uint16_t)val;
    Flash_MarkDirty();
}

/* 0x08035ACC */
static void Dlg_Tools_DelayShutInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)Menu_GetPresetU8()[6U];
    dlg->max_val = 200;
    dlg->min_val = 0;
    dlg->step = 1U;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08035AF0 */
static void Dlg_Tools_DelayShutOk(int32_t val, menu_item_t *item)
{
    (void)item;
    Menu_GetPresetU8()[6U] = (uint8_t)val;
    Flash_MarkDirty();
}

/* 0x08035AFC */
static void Dlg_Tools_SleepModeDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    const char *opts[2];
    opts[0] = GetLangString("\xD0\xDD\xC3\xDF\xD7\xF9", "Stand Sensor");
    opts[1] = GetLangString("\xB9\xA6\xC2\xCA\xBC\xEC\xB2\xE2", "Power Drop");
    int32_t idx = (*val_ptr >= 2) ? 1 : 0;
    UI_DrawDialogChoiceText(0U, 30U, opts[idx]);
}

/* 0x08035B3A */
static void Dlg_Tools_SleepModeInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    int32_t m = (int32_t)(Menu_GetPresetU8()[0x32U] >> 4);
    dlg->val = (m >= 1 && m <= 2) ? m : 1;
    dlg->min_val = 1;
    dlg->max_val = 2;
    dlg->step = 1U;
    dlg->draw_cb = Dlg_Tools_SleepModeDraw;
}

/* 0x08035B62 */
static void Dlg_Tools_SleepModeOk(int32_t val, menu_item_t *item)
{
    (void)item;
    volatile uint8_t *p = Menu_GetPresetU8();
    p[0x32U] = (uint8_t)((p[0x32U] & 0x0FU) | (((uint8_t)val) << 4));
    Flash_MarkDirty();
}

/* 0x08035CB0 */
static void Dlg_Tools_PeakPowerInit(menu_dlg_t *dlg, menu_item_t *item)
{
    uint16_t max_p = g_boot_max_pwr;
    if (g_factory_flag != 0U) {
        max_p = 500U;
    } else {
        uint8_t tt = g_tip_model_idx;
        if (tt == 0U || tt == 2U) {
            max_p = 90U;
        } else if (tt == 1U) {
            max_p = 240U;
        } else if (tt == 4U) {
            max_p = 45U;
        }
    }
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)Menu_GetPresetU8()[0x34U] * 5;
    dlg->max_val = (int32_t)max_p;
    dlg->min_val = 20;
    dlg->step = 5U;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08035D08 */
static void Dlg_Tools_PeakPowerOk(int32_t val, menu_item_t *item)
{
    (void)item;
    Menu_GetPresetU8()[0x34U] = (uint8_t)(val / 5);
    Flash_MarkDirty();
}

/* 0x08035B7A */
static void Dlg_TempLevel_EnableInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)((Menu_GetPresetU8()[0x32U] >> 3) & 1U);
    dlg->min_val = 0;
    dlg->max_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = UI_DrawOnOff;
}

/* 0x08035BA4 */
static void Dlg_TempLevel_EnableOk(int32_t val, menu_item_t *item)
{
    (void)item;
    volatile uint8_t *p = Menu_GetPresetU8();
    p[0x32U] = (uint8_t)((p[0x32U] & ~(1U << 3)) | (((uint8_t)val & 1U) << 3));
    Flash_MarkDirty();
}

/* 0x08035BB8 */
static void Dlg_TempLevel_ValInit(menu_dlg_t *dlg, menu_item_t *item)
{
    uint8_t idx = item->param[0];
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)Menu_GetPresetU16()[0x14U + idx];
    dlg->max_val = (int32_t)g_sys_cfg_u16[2U];
    dlg->min_val = (int32_t)g_sys_cfg_u16[3U];
    dlg->step = (uint8_t)g_sys_cfg_u16[4U];
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08035BF0 */
static void Dlg_TempLevel_ValOk(int32_t val, menu_item_t *item)
{
    uint8_t idx = item->param[0];
    volatile uint16_t *p16 = Menu_GetPresetU16();
    int8_t act = tip_ctrl_active_idx();
    if (act >= 0 && idx < 3U) {
        tip_profile_t *tp = &tip_ctrl_store()->profiles[act];
        if (tp->presets[0] == 0U) {
            tp->presets[0] = p16[0x14U];
            tp->presets[1] = p16[0x15U];
            tp->presets[2] = p16[0x16U];
        }
        tp->presets[idx] = (uint16_t)val;
        p16[0x14U + idx] = (uint16_t)val;
        tip_ctrl_mark_dirty();
    } else {
        p16[0x14U + idx] = (uint16_t)val;
        Flash_MarkDirty();
    }
}

/* 0x08035C02 */
static void Dlg_Pid_FloatInit(menu_dlg_t *dlg, menu_item_t *item)
{
    uint8_t idx = item->param[0];
    volatile float *fp = (volatile float *)(Menu_GetPresetU8() + 0x0CU + (uint32_t)idx * 4U);
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)(uint32_t)(*fp * 10.0f);
    dlg->max_val = 1000;
    dlg->min_val = 0;
    dlg->step = 1U;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08035C42 */
static void Dlg_Pid_FloatOk(int32_t val, menu_item_t *item)
{
    uint8_t idx = item->param[0];
    volatile float *fp = (volatile float *)(Menu_GetPresetU8() + 0x0CU + (uint32_t)idx * 4U);
    *fp = (float)val / 10.0f;
    Flash_MarkDirty();
}

/* 0x08035C68 */
static void Dlg_Pid_U16Init(menu_dlg_t *dlg, menu_item_t *item)
{
    uint8_t idx = item->param[0];
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)Menu_GetPresetU16()[0x0CU + idx];
    dlg->max_val = 1000;
    dlg->min_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08035C9E */
static void Dlg_Pid_U16Ok(int32_t val, menu_item_t *item)
{
    Menu_GetPresetU16()[0x0CU + item->param[0]] = (uint16_t)val;
    Flash_MarkDirty();
}

static uint8_t s_cal_help_drawn __attribute__((section(".v133_bss")));

/* 0x0803604C */
static void Dlg_Cal_Draw(int32_t *val_ptr, menu_item_t *item)
{
    char buf[44];
    uint8_t idx = item->param[0];
    g_cal_override_raw = (uint16_t)(*val_ptr);

    uint16_t cur_raw = g_cal_override_raw;
    uint16_t saved_raw = Menu_GetPresetU16()[0x10U + idx];
    int32_t amb_c = ((int32_t)g_amb_temp_dc + 5) / 10;
    int32_t target_c = 150 + 100 * (int32_t)idx + amb_c;
    int32_t live_t = (int32_t)(*(const volatile float *)0x20000EC4U);
    int32_t pct10 = ((int32_t)cur_raw - (int32_t)saved_raw) * 1000 / (int32_t)saved_raw;
    int32_t pct_i = pct10 / 10;
    int32_t pct_d = (pct10 < 0 ? -pct10 : pct10) % 10;

    tc22_sprintf(buf, "Target: %3dC   ", (int)target_c);
    LCD_ShowString_std(buf, 20U, 32U, 280U, 24U, 24U, 0x001FU, 0xFFFFU, 0U, 0U);
    tc22_sprintf(buf, "Live:%3dC  Trim:%+3d.%d%%   ", (int)live_t, (int)pct_i, (int)pct_d);
    LCD_ShowString_std(buf, 20U, 58U, 280U, 16U, 16U, 0x2104U, 0xFFFFU, 0U, 0U);

    uint16_t fb_chk = Thermocouple_GetTargetTemp();
    int32_t diff_pm = (((int32_t)(int16_t)fb_chk - (int32_t)(int16_t)cur_raw) * 1000) / (int32_t)cur_raw;
    if ((uint32_t)(diff_pm + 7) < 15U) {
        tc22_sprintf(buf, "Ready! Match probe to %3dC ", (int)target_c);
        LCD_ShowString_std(buf, 16U, 82U, 288U, 16U, 16U, 0x0540U, 0xFFFFU, 0U, 0U);
    } else {
        tc22_sprintf(buf, "Stabilizing temperature... ");
        LCD_ShowString_std(buf, 16U, 82U, 288U, 16U, 16U, 0xD340U, 0xFFFFU, 0U, 0U);
    }

    if (s_cal_help_drawn == 0U) {
        s_cal_help_drawn = 1U;
        char help[128];
        tc22_sprintf(help,
                     "1. Touch tip to 191/probe.\n"
                     "2. Turn knob until probe\n"
                     "   reads %3dC (wait 3s).\n"
                     "3. Click:Save  Hold:Cancel",
                     (int)target_c);
        LCD_ShowString_big(help, 16U, 104U, 288U, 72U, 16U, 0x3186U, 0xFFFFU, 0U);
    }

    if ((g_sys_cfg_u8[0x12DU] & 1U) != 0U) {
        tc22_sprintf(buf, "ADC:%4d FB:%4d   ", cur_raw, fb_chk);
        LCD_ShowString_std(buf, 16U, 178U, 288U, 16U, 16U, 0x630CU, 0xFFFFU, 0U, 0U);
    }

    if (g_error_flags != 0U) {
        g_cal_override_raw = 0U;
        Menu_ExitToHome();
    }
}

/* 0x080361B6 */
static void Dlg_Cal_Cancel(int32_t *val_ptr, menu_item_t *item)
{
    (void)val_ptr;
    (void)item;
    g_cal_override_raw = 0U;
}

/* 0x080361BE */
static void Dlg_Cal_Init(menu_dlg_t *dlg, menu_item_t *item)
{
    uint8_t idx = item->param[0];
    s_cal_help_drawn = 0U;
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)Menu_GetPresetU16()[0x10U + idx];
    dlg->max_val = 4080;
    dlg->min_val = 0;
    dlg->step = 5U;
    dlg->draw_cb = Dlg_Cal_Draw;
    dlg->long_cb = Dlg_Cal_Cancel;
    g_cal_override_raw = (uint16_t)dlg->val;
}

/* 0x080361FC */
static void Dlg_Cal_Ok(int32_t val, menu_item_t *item)
{
    Menu_GetPresetU16()[0x10U + item->param[0]] = (uint16_t)val;
    g_cal_override_raw = 0U;
    Flash_MarkDirty();
}

/* 0x0803745C */
static void Dlg_Dtc_MinTempInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)Menu_GetPresetU8()[0x30U];
    dlg->max_val = 50;
    dlg->min_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x08037486 */
static void Dlg_Dtc_MinTempOk(int32_t val, menu_item_t *item)
{
    (void)item;
    Menu_GetPresetU8()[0x30U] = (uint8_t)val;
    Flash_MarkDirty();
}

/* 0x08037492 */
static void Dlg_Dtc_MaxTempInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)Menu_GetPresetU8()[0x31U];
    dlg->min_val = 1;
    dlg->step = 1U;
    dlg->max_val = 50;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x080374B8 */
static void Dlg_Dtc_MaxTempOk(int32_t val, menu_item_t *item)
{
    (void)item;
    Menu_GetPresetU8()[0x31U] = (uint8_t)val;
    Flash_MarkDirty();
}

/* 0x080374C4 */
static void Dlg_Dtc_InterInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)Menu_GetPresetU8()[0x2FU];
    dlg->min_val = 1;
    dlg->step = 1U;
    dlg->max_val = 100;
    dlg->draw_cb = (void (*)(int32_t *, menu_item_t *))0;
}

/* 0x080374EA */
static void Dlg_Dtc_InterOk(int32_t val, menu_item_t *item)
{
    (void)item;
    Menu_GetPresetU8()[0x2FU] = (uint8_t)val;
    Flash_MarkDirty();
}

/* 0x080374F8 */
static void Dlg_Dtc_RatioDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    char buf[20];
    tc22_sprintf(buf, "%2.1f\xA1\xE6/W", (double)((float)(*val_ptr) / 10.0f));
    UI_DrawDialogChoiceText(0U, 30U, buf);
}

/* 0x08037526 */
static void Dlg_Dtc_RatioInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)(Menu_GetPresetU8()[0x2EU] >> 1);
    dlg->min_val = 1;
    dlg->step = 1U;
    dlg->max_val = 50;
    dlg->draw_cb = Dlg_Dtc_RatioDraw;
}

/* 0x0803754E */
static void Dlg_Dtc_RatioOk(int32_t val, menu_item_t *item)
{
    (void)item;
    volatile uint8_t *p = Menu_GetPresetU8();
    p[0x2EU] = (uint8_t)((p[0x2EU] & 1U) | (((uint8_t)val) << 1));
    Flash_MarkDirty();
}

/* 0x08037562 */
static void Dlg_Dtc_EnableInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    dlg->val = (int32_t)(Menu_GetPresetU8()[0x2EU] & 1U);
    dlg->min_val = 0;
    dlg->max_val = 1;
    dlg->step = 1U;
    dlg->draw_cb = UI_DrawOnOff;
}

/* 0x0803758C */
static void Dlg_Dtc_EnableOk(int32_t val, menu_item_t *item)
{
    (void)item;
    volatile uint8_t *p = Menu_GetPresetU8();
    p[0x2EU] = (uint8_t)((p[0x2EU] & 0xFEU) | ((uint8_t)val & 1U));
    Flash_MarkDirty();
}

/* -------------------------------------------------------------------------- */
/* v1.33 Tip Profiles & Tuning Wizard Menu Handlers                           */
/* -------------------------------------------------------------------------- */

static void Tip_SyncAutoIdLabel(void)
{
    uint8_t on = (tip_ctrl_store()->auto_id_en != 0U) ? 1U : 0U;
    g_tip_items[2].en = (on != 0U) ? "Auto-ID: ON" : "Auto-ID: OFF";
    g_tip_items[2].cn = (on != 0U) ? "\xD7\xD4\xB6\xAF\xCA\xB6\xB1\xF0:\xBF\xAA" : "\xD7\xD4\xB6\xAF\xCA\xB6\xB1\xF0:\xB9\xD8";
}

static void Menu_Click_EnterTipPage(void *a0, void *a1, menu_item_t *item)
{
    (void)item;
    Tip_SyncAutoIdLabel();
    Menu_EnterPage((menu_page_t *)a0, (uint8_t)(uintptr_t)a1, (void *)0);
}

static void Menu_ReturnToTipPage(void)
{
    Tip_SyncAutoIdLabel();
    Menu_EnterPage(&g_page_tips, 1U, (void *)0);
}

static void Menu_Click_TipWizard(void *a0, void *a1, menu_item_t *item)
{
    (void)a0;
    (void)a1;
    (void)item;
    tip_wizard_enter(Menu_ReturnToTipPage);
}

/* val mapping: 0 = Auto (ID->DOB), 1 = Force Stock PID, 2..(N+1) = Saved Slot 1..N */
static void Dlg_Tip_ActiveDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    char buf[32];
    int32_t v = *val_ptr;
    if (v == 0) {
        tc22_sprintf(buf, "Auto (ID->DOB)");
    } else if (v == 1) {
        tc22_sprintf(buf, "Stock PID");
    } else {
        uint8_t slot = (uint8_t)(v - 2);
        const tip_profile_t *p = &tip_ctrl_store()->profiles[slot];
        tc22_sprintf(buf, "%u:%s", (unsigned)(slot + 1U), tip_ctrl_name_by_idx(p->name_idx));
    }
    UI_DrawDialogChoiceText(0U, 30U, buf);
}

static void Dlg_Tip_ActiveInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title = GetLangStringMeta((const uint8_t *)item);
    uint8_t n = tip_ctrl_valid_count();
    uint8_t m = tip_ctrl_store()->manual_idx;
    if (m == TIP_SEL_AUTO)           dlg->val = 0;
    else if (m == TIP_SEL_STOCK_PID) dlg->val = 1;
    else if (m < n)                  dlg->val = (int32_t)m + 2;
    else                             dlg->val = 0;
    dlg->min_val = 0;
    dlg->max_val = (int32_t)n + 1;
    dlg->step    = 1U;
    dlg->draw_cb = Dlg_Tip_ActiveDraw;
}

static void Dlg_Tip_ActiveOk(int32_t val, menu_item_t *item)
{
    (void)item;
    tip_store_t *s = tip_ctrl_store();
    if (val == 0)      s->manual_idx = TIP_SEL_AUTO;
    else if (val == 1) s->manual_idx = TIP_SEL_STOCK_PID;
    else               s->manual_idx = (uint8_t)(val - 2);
    tip_ctrl_mark_dirty();
}

static void Dlg_Tip_AutoIdInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title   = GetLangStringMeta((const uint8_t *)item);
    dlg->val     = (int32_t)(tip_ctrl_store()->auto_id_en & 1U);
    dlg->min_val = 0;
    dlg->max_val = 1;
    dlg->step    = 1U;
    dlg->draw_cb = UI_DrawOnOff;
}

static void Dlg_Tip_AutoIdOk(int32_t val, menu_item_t *item)
{
    (void)item;
    tip_ctrl_store()->auto_id_en = (uint8_t)(val & 1);
    Tip_SyncAutoIdLabel();
    tip_ctrl_mark_dirty();
}

static int8_t s_tip_info_last_act __attribute__((section(".v133_bss")));

static void Dlg_Tip_InfoDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)val_ptr;
    (void)item;
    char buf[44];
    int8_t act = tip_ctrl_active_idx();
    if (act == s_tip_info_last_act) {
        return; /* Static info: draw once on entry or tip change -> zero flicker */
    }
    s_tip_info_last_act = act;
    LCD_Fill(16U, 80U, 304U, 210U, 0xFFFFU);
    if (act < 0) {
        tc22_sprintf(buf, "Mode: Stock PID");
        LCD_ShowString_std(buf, 20U, 88U, 280U, 20U, 16U, 0x2104U, 0xFFFFU, 0U, 0U);
        tc22_sprintf(buf, "Saved Tips: %u / %u", (unsigned)tip_ctrl_valid_count(), (unsigned)TIP_MAX_PROFILES);
        LCD_ShowString_std(buf, 20U, 114U, 280U, 20U, 16U, 0x630CU, 0xFFFFU, 0U, 0U);
        LCD_ShowString_std("Run Add/Tune Tip to enable DOB", 20U, 144U, 280U, 20U, 16U, 0x630CU, 0xFFFFU, 0U, 0U);
    } else {
        const tip_profile_t *p = &tip_ctrl_store()->profiles[act];
        tc22_sprintf(buf, "DOB+FF: %u:%s", (unsigned)(act + 1), tip_ctrl_name_by_idx(p->name_idx));
        LCD_ShowString_std(buf, 20U, 88U, 280U, 20U, 16U, 0x0540U, 0xFFFFU, 0U, 0U);
        int ci = (int)p->c_th, cd = (int)((p->c_th - (float)ci) * 100.0f + 0.5f);
        if (cd < 0) cd = 0;
        tc22_sprintf(buf, "C=%d.%02d J/K  R=%d K/W", ci, cd, (int)(p->r_th + 0.5f));
        LCD_ShowString_std(buf, 20U, 114U, 280U, 20U, 16U, 0x2104U, 0xFFFFU, 0U, 0U);
        tc22_sprintf(buf, "P=%uW  Kp=%d  tau=%ds",
                     (unsigned)p->p_max_w, (int)(p->kp + 0.5f), (int)(p->tau_cool_s + 0.5f));
        LCD_ShowString_std(buf, 20U, 140U, 280U, 20U, 16U, 0x2104U, 0xFFFFU, 0U, 0U);
        int rt_i = (int)p->r_tip_cpw;
        int rt_d = (int)((p->r_tip_cpw - (float)rt_i) * 100.0f + 0.5f);
        if (rt_d < 0) rt_d = 0;
        tc22_sprintf(buf, "Off:%+dC Rtip:%d.%02d %s",
                     (int)p->temp_offset_c, rt_i, rt_d,
                     (p->boost_en != 0U) ? "B:ON" : "B:OFF");
        LCD_ShowString_std(buf, 20U, 166U, 280U, 20U, 16U, 0x630CU, 0xFFFFU, 0U, 0U);
    }
}

static void Dlg_Tip_InfoInit(menu_dlg_t *dlg, menu_item_t *item)
{
    s_tip_info_last_act = -2; /* Force initial draw */
    dlg->title   = GetLangStringMeta((const uint8_t *)item);
    dlg->val     = 0;
    dlg->min_val = 0;
    dlg->max_val = 0;
    dlg->step    = 1U;
    dlg->draw_cb = Dlg_Tip_InfoDraw;
}

static void Dlg_Tip_BoostDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    char buf[32];
    uint8_t n = tip_ctrl_valid_count();
    if (n == 0U) {
        tc22_sprintf(buf, "No saved tips");
    } else {
        uint8_t slot = (uint8_t)(*val_ptr);
        const tip_profile_t *p = &tip_ctrl_store()->profiles[slot];
        tc22_sprintf(buf, "#%u %s:%s", (unsigned)(slot + 1U),
                     tip_ctrl_name_by_idx(p->name_idx),
                     (p->boost_en != 0U) ? "ON" : "OFF");
    }
    UI_DrawDialogChoiceText(0U, 30U, buf);
}

static void Dlg_Tip_BoostInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title   = GetLangStringMeta((const uint8_t *)item);
    uint8_t n    = tip_ctrl_valid_count();
    int8_t act   = tip_ctrl_active_idx();
    dlg->val     = (act >= 0 && act < (int8_t)n) ? (int32_t)act : 0;
    dlg->min_val = 0;
    dlg->max_val = (n > 0U) ? ((int32_t)n - 1) : 0;
    dlg->step    = 1U;
    dlg->draw_cb = Dlg_Tip_BoostDraw;
}

static void Dlg_Tip_BoostOk(int32_t val, menu_item_t *item)
{
    (void)item;
    uint8_t n = tip_ctrl_valid_count();
    if (n == 0U || val < 0 || val >= (int32_t)n) {
        return;
    }
    tip_profile_t *p = &tip_ctrl_store()->profiles[val];
    p->boost_en = (p->boost_en != 0U) ? 0U : 1U;
    tip_ctrl_mark_dirty();
}

/* val mapping: 0 = Cancel, 1..N = Delete Slot #val (compacts higher slots), N+1 = Delete All */
static void Dlg_Tip_DeleteDraw(int32_t *val_ptr, menu_item_t *item)
{
    (void)item;
    char buf[32];
    uint8_t n = tip_ctrl_valid_count();
    int32_t v = *val_ptr;
    if (n == 0U) {
        tc22_sprintf(buf, "No saved tips");
    } else if (v == 0) {
        tc22_sprintf(buf, "Cancel");
    } else if (v <= (int32_t)n) {
        uint8_t slot = (uint8_t)(v - 1);
        const tip_profile_t *p = &tip_ctrl_store()->profiles[slot];
        tc22_sprintf(buf, "Del #%u:%s", (unsigned)v, tip_ctrl_name_by_idx(p->name_idx));
    } else {
        tc22_sprintf(buf, "Delete ALL (%u)", (unsigned)n);
    }
    UI_DrawDialogChoiceText(0U, 30U, buf);
}

static void Dlg_Tip_DeleteInit(menu_dlg_t *dlg, menu_item_t *item)
{
    dlg->title   = GetLangStringMeta((const uint8_t *)item);
    uint8_t n    = tip_ctrl_valid_count();
    dlg->val     = 0;
    dlg->min_val = 0;
    dlg->max_val = (n > 0U) ? ((int32_t)n + 1) : 0;
    dlg->step    = 1U;
    dlg->draw_cb = Dlg_Tip_DeleteDraw;
}

static void Dlg_Tip_DeleteOk(int32_t val, menu_item_t *item)
{
    (void)item;
    uint8_t n = tip_ctrl_valid_count();
    if (n == 0U || val <= 0) {
        return;
    }
    if (val <= (int32_t)n) {
        tip_ctrl_delete_profile((uint8_t)(val - 1));
    } else {
        tip_ctrl_clear_profiles();
    }
}

/* -------------------------------------------------------------------------- */
/* SRAM Menu Descriptor Table Initialization                                  */
/* -------------------------------------------------------------------------- */

static void Menu_SetItem(menu_item_t *it, uint8_t (*vis)(void),
                         const char *cn, const char *en, const char *unit,
                         void (*click_cb)(void *, void *, menu_item_t *),
                         void *a0, void *a1, uint8_t p0)
{
    it->vis = vis;
    it->cn = cn;
    it->en = en;
    for (uint32_t i = 0U; i < 8U; i++) {
        it->unit[i] = 0;
    }
    if (unit != (const char *)0) {
        for (uint32_t i = 0U; i < 7U && unit[i] != '\0'; i++) {
            it->unit[i] = unit[i];
        }
    }
    it->click_cb = click_cb;
    it->a0 = a0;
    it->a1 = a1;
    it->param[0] = p0;
    it->param[1] = 0U;
    it->param[2] = 0U;
    it->param[3] = 0U;
}

static void Menu_SetPage(menu_page_t *pg, menu_item_t *items, uint8_t cnt, uint8_t row_h,
                         const menu_aux_t *aux,
                         void (*long_cb)(void *, void *, void *),
                         void *la0, void *la1, void *la2)
{
    pg->items = items;
    pg->cnt = cnt;
    pg->row_h = row_h;
    pg->aux = aux;
    pg->long_cb = long_cb;
    pg->la0 = la0;
    pg->la1 = la1;
    pg->la2 = la2;
}

void UI_MenuInitTables(void)
{
    extern uint8_t _v133_bss_start[];
    extern uint8_t _v133_bss_end[];
    for (uint8_t *p = _v133_bss_start; p < _v133_bss_end; p++) {
        *p = 0U;
    }

    g_menu_aux.w = 47U;
    g_menu_aux.h = 36U;
    g_menu_aux.fn = Menu_DrawRootIcon;

    g_lang_names[0] = "\xD6\xD0\xCE\xC4";
    g_lang_names[1] = "English";

    for (uint32_t i = 0U; i < 6U; i++) {
        g_menu.tool_names[i] = k_tool_names[i];
    }
    g_menu.lang_err[0] = '-';
    g_menu.lang_err[1] = '-';
    g_menu.lang_err[2] = '-';
    g_menu.lang_err[3] = '\0';

    /* PAGE_ROOT (0x200016F8, items 0x20001644) */
    Menu_SetItem(&g_root_items[0], (uint8_t (*)(void))0, "\xD6\xF7\xBB\xFA\xC9\xE8\xD6\xC3", "Station Settings", "-",
                 Menu_Click_EnterPage, (void *)&g_page_station, (void *)0, 0U);
    Menu_SetItem(&g_root_items[1], Menu_Vis_ToolConnected, "\xB9\xA4\xBE\xDF\xC9\xE8\xD6\xC3", "Tool Settings", "-",
                 Menu_Click_EnterPage, (void *)&g_page_tools, (void *)0, 0U);
    Menu_SetItem(&g_root_items[2], (uint8_t (*)(void))0, "\xC7\xD0\xBB\xBB\xD6\xF7\xCC\xE2", "Change Theme", "",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_ChangeThemeInit, (void *)0, 0U);
    Menu_SetItem(&g_root_items[3], (uint8_t (*)(void))0, "\xBB\xD6\xB8\xB4\xB3\xF6\xB3\xA7", "Factory Reset", "",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_RestoreInit, (void *)(uintptr_t)Dlg_RestoreOk, 0U);
    Menu_SetItem(&g_root_items[4], (uint8_t (*)(void))0, "\xB9\xD8\xD3\xDA", "About", "-",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_AboutInit, (void *)(uintptr_t)Dlg_AboutOk, 0U);
    Menu_SetPage(&g_page_root, g_root_items, 5U, 40U, &g_menu_aux,
                 Menu_Long_ExitToHome, (void *)0, (void *)0, (void *)0);

    /* PAGE_STATION (0x20001940, items 0x20001724) */
    Menu_SetItem(&g_station_items[0],  (uint8_t (*)(void))0, "\xC9\xE8\xB6\xA8\xD7\xEE\xB4\xF3\xCE\xC2\xB6\xC8", "Max Temp Limit", "\xA1\xE6",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_TempLimitInit, (void *)(uintptr_t)Dlg_Station_TempLimitOk, 0U);
    Menu_SetItem(&g_station_items[1],  (uint8_t (*)(void))0, "\xC9\xE8\xB6\xA8\xD7\xEE\xD0\xA1\xCE\xC2\xB6\xC8", "Min Temp Limit", "\xA1\xE6",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_TempLimitInit, (void *)(uintptr_t)Dlg_Station_TempLimitOk, 1U);
    Menu_SetItem(&g_station_items[2],  (uint8_t (*)(void))0, "\xCE\xC2\xB6\xC8\xB5\xF7\xD5\xFB\xB2\xBD\xBD\xF8", "Temp Step Size", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_TempLimitInit, (void *)(uintptr_t)Dlg_Station_TempLimitOk, 2U);
    Menu_SetItem(&g_station_items[3],  Menu_Vis_Hidden, "\xB5\xE7\xD1\xB9\xB1\xA3\xBB\xA4", "Min Input Voltage", "V",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_MinVoltInit, (void *)(uintptr_t)Dlg_Station_MinVoltOk, 0U);
    Menu_SetItem(&g_station_items[4],  (uint8_t (*)(void))0, "\xC4\xAC\xC8\xCF\xD6\xF7\xCC\xE2", "Home Theme", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_ThemeInit, (void *)(uintptr_t)Dlg_Station_ThemeOk, 0U);
    Menu_SetItem(&g_station_items[5],  Menu_Vis_StandSleepMode, "\xCD\xA3\xBB\xFA\xBB\xBD\xD0\xD1", "Shutdown Wake", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_ShutWakeInit, (void *)(uintptr_t)Dlg_Station_ShutWakeOk, 0U);
    Menu_SetItem(&g_station_items[6],  (uint8_t (*)(void))0, "\xB7\xE4\xC3\xF9\xC6\xF7\xD2\xF4\xC1\xBF", "Buzzer Volume", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_BuzzerInit, (void *)(uintptr_t)Dlg_Station_BuzzerOk, 0U);
    Menu_SetItem(&g_station_items[7],  (uint8_t (*)(void))0, "\xC6\xC1\xC4\xBB\xC1\xC1\xB6\xC8", "LCD Brightness", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_BrightInit, (void *)(uintptr_t)Dlg_Station_BrightOk, 0U);
    Menu_SetItem(&g_station_items[8],  (uint8_t (*)(void))0, "\xB7\xC0\xCC\xCC\xB1\xA3\xBB\xA4", "Scalding Protection", "",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_ScaldInit, (void *)(uintptr_t)Dlg_Station_ScaldOk, 0U);
    Menu_SetItem(&g_station_items[9],  (uint8_t (*)(void))0, "\xD3\xEF\xD1\xD4", "Language", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_LanguageInit, (void *)(uintptr_t)Dlg_Station_LanguageOk, 0U);
    Menu_SetItem(&g_station_items[10], (uint8_t (*)(void))0, "\xCE\xC2\xB6\xC8\xCB\xF8", "Temp Lock", "",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_TempLockInit, (void *)(uintptr_t)Dlg_Station_TempLockOk, 0U);
    Menu_SetItem(&g_station_items[11], (uint8_t (*)(void))0, "\xC3\xDC\xC2\xEB\xBF\xAA\xB9\xD8", "PIN Enable", "",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_PinEnableInit, (void *)(uintptr_t)Dlg_Station_PinEnableOk, 0U);
    Menu_SetItem(&g_station_items[12], (uint8_t (*)(void))0, "\xC3\xDC\xC2\xEB\xD0\xDE\xB8\xC4", "PIN Change", "",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_PinChangeInit, (void *)0, 0U);
    Menu_SetItem(&g_station_items[13], Menu_Vis_FactoryFlag, "\xB5\xF7\xCA\xD4\xD0\xC5\xCF\xA2", "Debug Info", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_DebugInfInit, (void *)(uintptr_t)Dlg_Station_DebugInfOk, 0U);
    Menu_SetItem(&g_station_items[14], Menu_Vis_FactoryFlag, "\xCE\xC2\xB6\xC8\xCF\xD4\xCA\xBE\xC4\xA3\xCA\xBD", "Temp Smoothing", "-",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Station_DispModeInit, (void *)(uintptr_t)Dlg_Station_DispModeOk, 8U);
    Menu_SetPage(&g_page_station, g_station_items, 15U, 28U, (const menu_aux_t *)0,
                 Menu_Long_EnterPage, (void *)&g_page_root, (void *)1U, (void *)0);

    /* PAGE_TOOLS (0x20001DC8, items 0x20001C3C) */
    Menu_SetItem(&g_tools_items[0],  (uint8_t (*)(void))0, "\xD0\xDD\xC3\xDF\xC9\xE8\xB6\xA8\xCE\xC2\xB6\xC8", "Sleep Temp", "\xA1\xE6",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tools_SleepTempInit, (void *)(uintptr_t)Dlg_Tools_SleepTempOk, 0U);
    Menu_SetItem(&g_tools_items[1],  (uint8_t (*)(void))0, "\xD0\xDD\xC3\xDF\xB5\xC8\xB4\xFD\xCA\xB1\xBC\xE4", "Sleep Delay", "s",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tools_DelaySleepInit, (void *)(uintptr_t)Dlg_Tools_DelaySleepOk, 0U);
    Menu_SetItem(&g_tools_items[2],  (uint8_t (*)(void))0, "\xCD\xA3\xBB\xFA\xB5\xC8\xB4\xFD\xCA\xB1\xBC\xE4", "Shutdown Delay", "min",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tools_DelayShutInit, (void *)(uintptr_t)Dlg_Tools_DelayShutOk, 0U);
    Menu_SetItem(&g_tools_items[3],  (uint8_t (*)(void))0, "\xD0\xDD\xC3\xDF\xB7\xBD\xCA\xBD", "Sleep Mode", "-",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tools_SleepModeInit, (void *)(uintptr_t)Dlg_Tools_SleepModeOk, 0U);
    Menu_SetItem(&g_tools_items[4],  (uint8_t (*)(void))0, "\xD7\xEE\xB4\xF3\xB9\xA6\xC2\xCA", "Max Power", "W",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tools_PeakPowerInit, (void *)(uintptr_t)Dlg_Tools_PeakPowerOk, 0U);
    Menu_SetItem(&g_tools_items[5],  (uint8_t (*)(void))0, "\xBF\xEC\xBD\xDD\xCE\xC2\xB6\xC8\xC9\xE8\xD6\xC3", "Quick Presets", "-",
                 Menu_Click_EnterPage, (void *)&g_page_temp_level, (void *)0, 0U);
    Menu_SetItem(&g_tools_items[6],  (uint8_t (*)(void))0, "\xCE\xC2\xB6\xC8\xC6\xAB\xD2\xC6", "Tip Temp Offset", "\xA1\xE6",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tools_OffsetTempInit, (void *)(uintptr_t)Dlg_Tools_OffsetTempOk, 0U);
    Menu_SetItem(&g_tools_items[7],  (uint8_t (*)(void))0, "\xCE\xC2\xB6\xC8\xB1\xEA\xB6\xA8", "Handle TC Curve", "-",
                 Menu_Click_EnterPage, (void *)&g_page_cal, (void *)0, 0U);
    Menu_SetItem(&g_tools_items[8],  (uint8_t (*)(void))0, "PID\xC9\xE8\xD6\xC3", "PID", "-",
                 Menu_Click_EnterPage, (void *)&g_page_pid, (void *)0, 0U);
    Menu_SetItem(&g_tools_items[9],  (uint8_t (*)(void))0, "\xB6\xAF\xCC\xAC\xCE\xC2\xB6\xC8\xB2\xB9\xB3\xA5", "Dynamic Boost", "-",
                 Menu_Click_EnterPage, (void *)&g_page_dtc, (void *)0, 0U);
    Menu_SetItem(&g_tools_items[10], Menu_Vis_PowerDropMode, "\xB9\xA6\xC2\xCA\xD0\xDD\xC3\xDF\xE3\xD0\xD6\xB5", "Sleep Power Min", "W",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tools_PdstValInit, (void *)(uintptr_t)Dlg_Tools_PdstValOk, 0U);
    /* Place Tip Profiles at the TOP of Tool Settings (index 0), followed by stock items
     * omitting stock Dynamic Boost (index 9; per-tip Tip Boost lives inside Tip Profiles). */
    Menu_SetItem(&g_tools_items_ext[0], (uint8_t (*)(void))0, "\xC0\xD3\xCC\xFA\xCD\xB7\xC5\xE4\xD6\xC3", "Tip Profiles", "-",
                 Menu_Click_EnterTipPage, (void *)&g_page_tips, (void *)0, 0U);
    uint32_t dst_idx = 1U;
    for (uint32_t i = 0U; i < 11U; i++) {
        if (i == 9U) continue; /* Remove stock Dynamic Boost from Tool Settings */
        g_tools_items_ext[dst_idx++] = g_tools_items[i];
    }
    Menu_SetPage(&g_page_tools, g_tools_items_ext, (uint8_t)dst_idx, 28U, (const menu_aux_t *)0,
                 Menu_Long_EnterPage, (void *)&g_page_root, (void *)1U, (void *)0);

    /* PAGE_TIPS (V133RAM) */
    Menu_SetItem(&g_tip_items[0], (uint8_t (*)(void))0, "\xD0\xC2\xD4\xF6/\xD5\xFB\xB6\xA8", "Add / Tune Tip", "-",
                 Menu_Click_TipWizard, (void *)0, (void *)0, 0U);
    Menu_SetItem(&g_tip_items[1], (uint8_t (*)(void))0, "\xBF\xD8\xD6\xC6\xC4\xA3\xCA\xBD", "Control Mode", "-",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tip_ActiveInit, (void *)(uintptr_t)Dlg_Tip_ActiveOk, 0U);
    Menu_SetItem(&g_tip_items[2], (uint8_t (*)(void))0, "\xD7\xD4\xB6\xAF\xCA\xB6\xB1\xF0:\xBF\xAA", "Auto-ID: ON", "-",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tip_AutoIdInit, (void *)(uintptr_t)Dlg_Tip_AutoIdOk, 0U);
    Menu_SetItem(&g_tip_items[3], (uint8_t (*)(void))0, "\xB5\xA5\xCD\xB7\xB2\xB9\xCE\xC2", "Tip Boost", "-",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tip_BoostInit, (void *)(uintptr_t)Dlg_Tip_BoostOk, 0U);
    Menu_SetItem(&g_tip_items[4], (uint8_t (*)(void))0, "\xC4\xA3\xD0\xCD\xD7\xB4\xCC\xAC", "Tip Info", "-",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tip_InfoInit, (void *)0, 0U);
    Menu_SetItem(&g_tip_items[5], (uint8_t (*)(void))0, "\xC9\xBE\xB3\xFD\xC5\xE4\xD6\xC3", "Delete Tip", "-",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Tip_DeleteInit, (void *)(uintptr_t)Dlg_Tip_DeleteOk, 0U);
    Menu_SetPage(&g_page_tips, g_tip_items, 6U, 28U, (const menu_aux_t *)0,
                 Menu_Long_EnterPage, (void *)&g_page_tools, (void *)1U, (void *)0);

    /* PAGE_TEMP_LEVEL (0x20001C1C, items 0x20001B8C) */
    Menu_SetItem(&g_temp_level_items[0], Menu_Vis_PresetsEnabled, "\xBF\xEC\xBD\xDD\xCE\xC2\xB6\xC8" "1", "Preset 1 Temp", "\xA1\xE6",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_TempLevel_ValInit, (void *)(uintptr_t)Dlg_TempLevel_ValOk, 0U);
    Menu_SetItem(&g_temp_level_items[1], Menu_Vis_PresetsEnabled, "\xBF\xEC\xBD\xDD\xCE\xC2\xB6\xC8" "2", "Preset 2 Temp", "\xA1\xE6",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_TempLevel_ValInit, (void *)(uintptr_t)Dlg_TempLevel_ValOk, 1U);
    Menu_SetItem(&g_temp_level_items[2], Menu_Vis_PresetsEnabled, "\xBF\xEC\xBD\xDD\xCE\xC2\xB6\xC8" "3", "Preset 3 Temp", "\xA1\xE6",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_TempLevel_ValInit, (void *)(uintptr_t)Dlg_TempLevel_ValOk, 2U);
    Menu_SetItem(&g_temp_level_items[3], Menu_Vis_NoFanFlag, "\xBF\xEC\xBD\xDD\xCE\xC2\xB6\xC8\xBF\xAA\xB9\xD8", "Enable Presets", "-",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_TempLevel_EnableInit, (void *)(uintptr_t)Dlg_TempLevel_EnableOk, 0U);
    Menu_SetPage(&g_page_temp_level, g_temp_level_items, 4U, 28U, (const menu_aux_t *)0,
                 Menu_Long_EnterPage, (void *)&g_page_tools, (void *)1U, (void *)0);

    /* PAGE_CAL (0x20001A04, items 0x20001974) */
    Menu_SetItem(&g_cal_items[0], (uint8_t (*)(void))0, "\xB1\xEA\xB6\xA8" "150\xA1\xE6", "Pt 1: 150C+Amb", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Cal_Init, (void *)(uintptr_t)Dlg_Cal_Ok, 0U);
    Menu_SetItem(&g_cal_items[1], (uint8_t (*)(void))0, "\xB1\xEA\xB6\xA8" "250\xA1\xE6", "Pt 2: 250C+Amb", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Cal_Init, (void *)(uintptr_t)Dlg_Cal_Ok, 1U);
    Menu_SetItem(&g_cal_items[2], (uint8_t (*)(void))0, "\xB1\xEA\xB6\xA8" "350\xA1\xE6", "Pt 3: 350C+Amb", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Cal_Init, (void *)(uintptr_t)Dlg_Cal_Ok, 2U);
    Menu_SetItem(&g_cal_items[3], (uint8_t (*)(void))0, "\xB1\xEA\xB6\xA8" "450\xA1\xE6", "Pt 4: 450C+Amb", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Cal_Init, (void *)(uintptr_t)Dlg_Cal_Ok, 3U);
    Menu_SetPage(&g_page_cal, g_cal_items, 4U, 28U, (const menu_aux_t *)0,
                 Menu_Long_EnterPage, (void *)&g_page_tools, (void *)1U, (void *)0);

    /* PAGE_PID (0x20001B6C, items 0x20001A94) */
    Menu_SetItem(&g_pid_items[0], (uint8_t (*)(void))0, "Kp", "Kp", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Pid_FloatInit, (void *)(uintptr_t)Dlg_Pid_FloatOk, 0U);
    Menu_SetItem(&g_pid_items[1], (uint8_t (*)(void))0, "Ki", "Ki", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Pid_FloatInit, (void *)(uintptr_t)Dlg_Pid_FloatOk, 1U);
    Menu_SetItem(&g_pid_items[2], (uint8_t (*)(void))0, "Kd", "Kd", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Pid_FloatInit, (void *)(uintptr_t)Dlg_Pid_FloatOk, 2U);
    Menu_SetItem(&g_pid_items[3], (uint8_t (*)(void))0, "PID\xBF\xD8\xD6\xC6\xB4\xF8", "PID Control Zone", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Pid_U16Init, (void *)(uintptr_t)Dlg_Pid_U16Ok, 0U);
    Menu_SetItem(&g_pid_items[4], Menu_Vis_FactoryFlag, "PID\xD7\xEE\xB4\xF3\xCA\xE4\xB3\xF6", "Max PID Output", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Pid_U16Init, (void *)(uintptr_t)Dlg_Pid_U16Ok, 1U);
    Menu_SetItem(&g_pid_items[5], Menu_Vis_FactoryFlag, "PID\xC6\xB5\xC2\xCA", "PID Frequency", " ",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Pid_U16Init, (void *)(uintptr_t)Dlg_Pid_U16Ok, 2U);
    Menu_SetPage(&g_page_pid, g_pid_items, 6U, 29U, (const menu_aux_t *)0,
                 Menu_Long_EnterPage, (void *)&g_page_tools, (void *)1U, (void *)0);

    /* PAGE_DTC (0x200002C0, items 0x2000020C) */
    Menu_SetItem(&g_dtc_items[0], (uint8_t (*)(void))0, "\xB6\xAF\xCC\xAC\xB2\xB9\xCE\xC2\xBF\xAA\xB9\xD8", "Enable Boost", "-",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Dtc_EnableInit, (void *)(uintptr_t)Dlg_Dtc_EnableOk, 0U);
    Menu_SetItem(&g_dtc_items[1], Menu_Vis_DtcEnabled, "\xB4\xA5\xB7\xA2\xB9\xA6\xC2\xCA", "Trigger Power", "W",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Dtc_InterInit, (void *)(uintptr_t)Dlg_Dtc_InterOk, 0U);
    Menu_SetItem(&g_dtc_items[2], Menu_Vis_DtcEnabled, "\xD7\xEE\xD0\xA1\xB2\xB9\xB3\xA5\xCE\xC2\xB6\xC8", "Min Boost Temp", "\xA1\xE6",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Dtc_MinTempInit, (void *)(uintptr_t)Dlg_Dtc_MinTempOk, 1U);
    Menu_SetItem(&g_dtc_items[3], Menu_Vis_DtcEnabled, "\xD7\xEE\xB4\xF3\xB2\xB9\xB3\xA5\xCE\xC2\xB6\xC8", "Max Boost Temp", "\xA1\xE6",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Dtc_MaxTempInit, (void *)(uintptr_t)Dlg_Dtc_MaxTempOk, 2U);
    Menu_SetItem(&g_dtc_items[4], Menu_Vis_DtcEnabled, "\xB2\xB9\xB3\xA5\xCF\xB5\xCA\xFD", "Boost Ratio", "\xA1\xE6/W",
                 Menu_Click_EnterDialog, (void *)(uintptr_t)Dlg_Dtc_RatioInit, (void *)(uintptr_t)Dlg_Dtc_RatioOk, 2U);
    Menu_SetPage(&g_page_dtc, g_dtc_items, 5U, 28U, (const menu_aux_t *)0,
                 Menu_Long_EnterPage, (void *)&g_page_tools, (void *)1U, (void *)0);
}
