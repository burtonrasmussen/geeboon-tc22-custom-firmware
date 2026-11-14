/* Relocate all 260 imported pointer words before application use.
 * Menu records retain the existing typed C definitions; their full initialized
 * bytes and every pointer target/string are checked against stock separately.
 * Called by the application's reset path before main.
 */
#include <stdint.h>
extern void UI_MenuInitTables(void);
extern void UI_EnterTheme0(void);
extern void UI_EnterTheme1(void);

void r128_relocate_data(void)
{
    UI_MenuInitTables();
    *(volatile uintptr_t *)0x20001630U = (uintptr_t)UI_EnterTheme0;
    *(volatile uintptr_t *)0x20001634U = (uintptr_t)UI_EnterTheme1;
}
