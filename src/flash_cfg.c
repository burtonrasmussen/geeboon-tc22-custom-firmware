/**
 * @file flash_cfg.c
 * @brief Decompiled internal flash settings persistence (v1.28).
 *
 * Settings struct at 0x20000430 (0x98 halfwords = 304 bytes) is stored at
 * internal flash page 0x0800B800 (just below the 0x0800C000 application base).
 *
 * Addresses:
 *   - 0x08032650: Flash_SaveIfDirty
 *   - 0x08032690: Flash_MarkDirty
 */

#include "tc22_hw.h"

#define SETTINGS_FLASH_ADDR     0x0800B800U
#define SETTINGS_HALFWORDS      0x98U       /* 152 halfwords = 304 bytes */

#define g_settings_dirty_flag   (*(volatile uint8_t *)(0x20000430U + 0x140U))

#include <stdint.h>

extern void Heater_EmergencyOff(uint8_t val);                   /* 0x0802E390 */

#define BKP_BASE                0x40006C00U
#define FLASH_ACR               (*(volatile uint32_t *)0x40022000U)
#define FLASH_KEYR              (*(volatile uint32_t *)0x40022004U)
#define FLASH_OPTKEYR           (*(volatile uint32_t *)0x40022008U)
#define FLASH_SR                (*(volatile uint32_t *)0x4002200CU)
#define FLASH_CR                (*(volatile uint32_t *)0x40022010U)
#define FLASH_AR                (*(volatile uint32_t *)0x40022014U)
#define FLASH_OBR               (*(volatile uint32_t *)0x4002201CU)
#define OB_BASE                 0x1FFFF800U

/**
 * @brief Enable/disable write access to RTC and Backup registers.
 * Address: 0x08032E5C
 */
void PWR_BackupAccessCmd(uint8_t en)
{
    *(volatile uint32_t *)0x420D8600U = en;
}

/**
 * @brief Write a 16-bit value to a Backup domain register.
 * Address: 0x08032E62
 */
void BKP_WriteBackupRegister(uint16_t reg_offset, uint16_t val)
{
    *(volatile uint32_t *)(uintptr_t)(BKP_BASE + reg_offset) = val;
}

/**
 * @brief Read a 16-bit value from a Backup domain register.
 * Address: 0x08032E7E
 */
uint16_t BKP_ReadBackupRegister(uint16_t reg_offset)
{
    return *(volatile uint16_t *)(uintptr_t)(BKP_BASE + reg_offset);
}

/**
 * @brief Enable/disable BKP Tamper pin (0x08032EA0).
 */
void BKP_TamperPinCmd(uint8_t en)
{
    *(volatile uint32_t *)0x420E0020U = en;
}

/**
 * @brief Configure Flash wait-state latency.
 * Address: 0x08032EAC
 */
void Flash_SetLatency(uint32_t latency)
{
    FLASH_ACR = (FLASH_ACR & 0x38U) | latency;
}

/**
 * @brief Enable or disable Flash prefetch buffer.
 * Address: 0x08032EBC
 */
void Flash_PrefetchBufferCmd(uint32_t cmd)
{
    FLASH_ACR &= ~0x10U;
    FLASH_ACR |= cmd;
}

/**
 * @brief Unlock internal Flash controller for erase/program.
 * Address: 0x08032ED0
 */
void Flash_Unlock(void)
{
    FLASH_KEYR = 0x45670123U;
    FLASH_KEYR = 0xCDEF89ABU;
}

/**
 * @brief Lock internal Flash controller.
 * Address: 0x08032EE2
 */
void Flash_Lock(void)
{
    FLASH_CR |= 0x80U;
}

static inline uint8_t Flash_GetStatus(void)
{
    if ((FLASH_SR & 0x01U) != 0U) {
        return 1U; /* FLASH_BUSY */
    }
    if ((FLASH_SR & 0x04U) != 0U) {
        return 2U; /* FLASH_ERROR_PG */
    }
    if ((FLASH_SR & 0x10U) != 0U) {
        return 3U; /* FLASH_ERROR_WRP */
    }
    return 4U; /* FLASH_COMPLETE */
}

/**
 * @brief Wait for Flash operation completion or timeout.
 * Address: 0x080330EC
 */
uint8_t Flash_WaitForLastOperation(uint32_t timeout)
{
    uint8_t status = Flash_GetStatus();
    while (status == 1U && timeout != 0U) {
        status = Flash_GetStatus();
        timeout--;
    }
    if (timeout == 0U) {
        status = 5U; /* FLASH_TIMEOUT */
    }
    return status;
}

/**
 * @brief Erase one 2 KB internal Flash page.
 * Address: 0x08032EF0
 */
void Flash_ErasePage(uint32_t page_addr)
{
    if (Flash_WaitForLastOperation(0x000FFFFFU) == 4U) {
        FLASH_CR |= 0x02U;
        FLASH_AR = page_addr;
        FLASH_CR |= 0x40U;
        (void)Flash_WaitForLastOperation(0x000FFFFFU);
        FLASH_CR &= 0x1FFDU;
    }
}

/**
 * @brief Program one 16-bit halfword into internal Flash (RDP helper at 0x08032F2A).
 * Address: 0x08032FA2
 */
void Flash_ProgramHalfWord(uint32_t addr, uint16_t hw)
{
    if (Flash_WaitForLastOperation(0x0000FFFFU) == 4U) {
        FLASH_CR |= 0x01U;
        *(volatile uint16_t *)(uintptr_t)addr = hw;
        (void)Flash_WaitForLastOperation(0x0000FFFFU);
        FLASH_CR &= 0x1FFEU;
    }
}

/**
 * @brief Restore all user/calibration settings at 0x20000430 to factory defaults.
 * Address: 0x080322B8
 */
void Settings_ResetDefaults(void)
{
    volatile uint8_t *s8 = (volatile uint8_t *)0x20000430U;

    /* Derived from stock 0x080322B8 by running the stock routine over zero,
     * 0xFF, 0xA5, 0x0F, 0x55, 0x33 and 0xCC initial patterns and
     * classifying each byte against the disassembly. 250 bytes are fixed
     * constants, 68 bytes are left untouched by stock, and 6 bytes are
     * partial-bit read-modify-writes.  The old 304-byte table copy clobbered
     * the 68 preserved bytes and four calibration bitfields.
     * v1.31 adds one intentional default (0x10 theme/scald) and the 0x13
     * migration marker; both are outside stock's written set. */
    s8[0x000U] = 0x30U;
    s8[0x001U] = 0x01U;
    s8[0x002U] = 0x00U;
    s8[0x003U] = 0x00U;
    s8[0x004U] = 0xE0U;
    s8[0x005U] = 0x01U;
    s8[0x006U] = 0x64U;
    s8[0x007U] = 0x00U;
    s8[0x008U] = 0x05U;
    s8[0x009U] = 0x00U;
    s8[0x00AU] = 0x09U;
    s8[0x00BU] = 0x00U;
    s8[0x00CU] = 0x00U;
    s8[0x00DU] = 0x00U;
    s8[0x00EU] = 0x02U;
    s8[0x00FU] = 0x75U;
    /* v1.31 deliberate default delta (stock v1.28 = 0x30): theme=1 (Graph),
     * shut_wake=1, pin=0, scalding protection=1 (enabled). */
    s8[0x010U] = 0xB1U;
    s8[0x011U] = 0x00U;
    s8[0x012U] = 0x00U;
    /* v1.31 settings-migration marker. Byte 0x13 is never read or written by
     * stock v1.28 or by the AT serial commands; a flash block carrying anything
     * else is a pre-v1.31 image and is migrated once by Board_InitFromBkp(). */
    s8[0x013U] = 0x31U;
    s8[0x014U] = 0x5EU;
    s8[0x015U] = 0x01U;
    s8[0x016U] = 0xA0U;
    s8[0x017U] = 0x00U;
    s8[0x018U] = 0x3CU;
    s8[0x019U] = 0x00U;
    s8[0x01AU] = 0x0AU;
    s8[0x01BU] = 0x00U;
    s8[0x020U] = 0x00U;
    s8[0x021U] = 0x00U;
    s8[0x022U] = 0x20U;
    s8[0x023U] = 0x41U;
    s8[0x024U] = 0x00U;
    s8[0x025U] = 0x00U;
    s8[0x026U] = 0x00U;
    s8[0x027U] = 0x3FU;
    s8[0x028U] = 0x00U;
    s8[0x029U] = 0x00U;
    s8[0x02AU] = 0x00U;
    s8[0x02BU] = 0x3FU;
    s8[0x02CU] = 0x1EU;
    s8[0x02DU] = 0x00U;
    s8[0x02EU] = 0xB6U;
    s8[0x02FU] = 0x03U;
    s8[0x030U] = 0x0AU;
    s8[0x031U] = 0x00U;
    s8[0x034U] = 0x50U;
    s8[0x035U] = 0x05U;
    s8[0x036U] = 0x4AU;
    s8[0x037U] = 0x06U;
    s8[0x038U] = 0xA1U;
    s8[0x039U] = 0x09U;
    s8[0x03AU] = 0xA5U;
    s8[0x03BU] = 0x0BU;
    s8[0x03CU] = 0x04U;
    s8[0x03DU] = 0x01U;
    s8[0x03EU] = 0x36U;
    s8[0x03FU] = 0x01U;
    s8[0x040U] = 0x5EU;
    s8[0x041U] = 0x01U;
    s8[0x042U] = 0x14U;
    s8[0x043U] = 0x19U;
    s8[0x044U] = 0x05U;
    s8[0x045U] = 0x32U;
    s8[0x047U] = 0x07U;
    s8[0x048U] = 0x0FU;
    s8[0x04CU] = 0x5EU;
    s8[0x04DU] = 0x01U;
    s8[0x04EU] = 0xA0U;
    s8[0x04FU] = 0x00U;
    s8[0x050U] = 0x00U;
    s8[0x051U] = 0x00U;
    s8[0x052U] = 0x0AU;
    s8[0x053U] = 0x00U;
    s8[0x058U] = 0x00U;
    s8[0x059U] = 0x00U;
    s8[0x05AU] = 0x90U;
    s8[0x05BU] = 0x41U;
    s8[0x05CU] = 0x00U;
    s8[0x05DU] = 0x00U;
    s8[0x05EU] = 0x80U;
    s8[0x05FU] = 0x3FU;
    s8[0x060U] = 0x00U;
    s8[0x061U] = 0x00U;
    s8[0x062U] = 0xA0U;
    s8[0x063U] = 0x40U;
    s8[0x064U] = 0x28U;
    s8[0x065U] = 0x00U;
    s8[0x066U] = 0xB6U;
    s8[0x067U] = 0x03U;
    s8[0x068U] = 0x32U;
    s8[0x069U] = 0x00U;
    s8[0x06CU] = 0x74U;
    s8[0x06DU] = 0x04U;
    s8[0x06EU] = 0xA8U;
    s8[0x06FU] = 0x07U;
    s8[0x070U] = 0x22U;
    s8[0x071U] = 0x0BU;
    s8[0x072U] = 0x8EU;
    s8[0x073U] = 0x0DU;
    s8[0x074U] = 0x04U;
    s8[0x075U] = 0x01U;
    s8[0x076U] = 0x36U;
    s8[0x077U] = 0x01U;
    s8[0x078U] = 0x5EU;
    s8[0x079U] = 0x01U;
    s8[0x07AU] = 0x14U;
    s8[0x07BU] = 0x1EU;
    s8[0x07CU] = 0x05U;
    s8[0x07DU] = 0x32U;
    s8[0x07FU] = 0x0FU;
    s8[0x080U] = 0x24U;
    s8[0x084U] = 0x5EU;
    s8[0x085U] = 0x01U;
    s8[0x086U] = 0xA0U;
    s8[0x087U] = 0x00U;
    s8[0x088U] = 0x00U;
    s8[0x089U] = 0x00U;
    s8[0x08AU] = 0x0AU;
    s8[0x08BU] = 0x00U;
    s8[0x090U] = 0x00U;
    s8[0x091U] = 0x00U;
    s8[0x092U] = 0x40U;
    s8[0x093U] = 0x41U;
    s8[0x094U] = 0x00U;
    s8[0x095U] = 0x00U;
    s8[0x096U] = 0x00U;
    s8[0x097U] = 0x3FU;
    s8[0x098U] = 0x00U;
    s8[0x099U] = 0x00U;
    s8[0x09AU] = 0x00U;
    s8[0x09BU] = 0x40U;
    s8[0x09CU] = 0x1EU;
    s8[0x09DU] = 0x00U;
    s8[0x09EU] = 0x58U;
    s8[0x09FU] = 0x02U;
    s8[0x0A0U] = 0x64U;
    s8[0x0A1U] = 0x00U;
    s8[0x0A4U] = 0xA4U;
    s8[0x0A5U] = 0x01U;
    s8[0x0A6U] = 0xDFU;
    s8[0x0A7U] = 0x02U;
    s8[0x0A8U] = 0x1AU;
    s8[0x0A9U] = 0x04U;
    s8[0x0AAU] = 0x6EU;
    s8[0x0ABU] = 0x05U;
    s8[0x0ACU] = 0x04U;
    s8[0x0ADU] = 0x01U;
    s8[0x0AEU] = 0x36U;
    s8[0x0AFU] = 0x01U;
    s8[0x0B0U] = 0x5EU;
    s8[0x0B1U] = 0x01U;
    s8[0x0B2U] = 0x14U;
    s8[0x0B3U] = 0x0AU;
    s8[0x0B4U] = 0x05U;
    s8[0x0B5U] = 0x32U;
    s8[0x0B7U] = 0x0AU;
    s8[0x0B8U] = 0x09U;
    s8[0x0BCU] = 0x5EU;
    s8[0x0BDU] = 0x01U;
    s8[0x0BEU] = 0xA0U;
    s8[0x0BFU] = 0x00U;
    s8[0x0C0U] = 0x00U;
    s8[0x0C1U] = 0x00U;
    s8[0x0C2U] = 0x0AU;
    s8[0x0C3U] = 0x00U;
    s8[0x0C8U] = 0x00U;
    s8[0x0C9U] = 0x00U;
    s8[0x0CAU] = 0x98U;
    s8[0x0CBU] = 0x41U;
    s8[0x0CCU] = 0x00U;
    s8[0x0CDU] = 0x00U;
    s8[0x0CEU] = 0x80U;
    s8[0x0CFU] = 0x3FU;
    s8[0x0D0U] = 0x00U;
    s8[0x0D1U] = 0x00U;
    s8[0x0D2U] = 0xA0U;
    s8[0x0D3U] = 0x40U;
    s8[0x0D4U] = 0x28U;
    s8[0x0D5U] = 0x00U;
    s8[0x0D6U] = 0xB6U;
    s8[0x0D7U] = 0x03U;
    s8[0x0D8U] = 0x32U;
    s8[0x0D9U] = 0x00U;
    s8[0x0DCU] = 0x74U;
    s8[0x0DDU] = 0x04U;
    s8[0x0DEU] = 0xA8U;
    s8[0x0DFU] = 0x07U;
    s8[0x0E0U] = 0x45U;
    s8[0x0E1U] = 0x0BU;
    s8[0x0E2U] = 0x98U;
    s8[0x0E3U] = 0x0DU;
    s8[0x0E4U] = 0x04U;
    s8[0x0E5U] = 0x01U;
    s8[0x0E6U] = 0x36U;
    s8[0x0E7U] = 0x01U;
    s8[0x0E8U] = 0x5EU;
    s8[0x0E9U] = 0x01U;
    s8[0x0EAU] = 0x14U;
    s8[0x0EBU] = 0x3CU;
    s8[0x0ECU] = 0x05U;
    s8[0x0EDU] = 0x32U;
    s8[0x0EFU] = 0x14U;
    s8[0x0F0U] = 0x4CU;
    s8[0x0F4U] = 0x5EU;
    s8[0x0F5U] = 0x01U;
    s8[0x0F6U] = 0xA0U;
    s8[0x0F7U] = 0x00U;
    s8[0x0F8U] = 0x00U;
    s8[0x0F9U] = 0x00U;
    s8[0x0FAU] = 0x0AU;
    s8[0x0FBU] = 0x00U;
    s8[0x100U] = 0x00U;
    s8[0x101U] = 0x00U;
    s8[0x102U] = 0x40U;
    s8[0x103U] = 0x41U;
    s8[0x104U] = 0x00U;
    s8[0x105U] = 0x00U;
    s8[0x106U] = 0x00U;
    s8[0x107U] = 0x3FU;
    s8[0x108U] = 0x00U;
    s8[0x109U] = 0x00U;
    s8[0x10AU] = 0x00U;
    s8[0x10BU] = 0x40U;
    s8[0x10CU] = 0x1EU;
    s8[0x10DU] = 0x00U;
    s8[0x10EU] = 0xE6U;
    s8[0x10FU] = 0x00U;
    s8[0x110U] = 0x64U;
    s8[0x111U] = 0x00U;
    s8[0x114U] = 0xF0U;
    s8[0x115U] = 0x01U;
    s8[0x116U] = 0xA2U;
    s8[0x117U] = 0x03U;
    s8[0x118U] = 0xE2U;
    s8[0x119U] = 0x04U;
    s8[0x11AU] = 0x2CU;
    s8[0x11BU] = 0x06U;
    s8[0x11CU] = 0x04U;
    s8[0x11DU] = 0x01U;
    s8[0x11EU] = 0x36U;
    s8[0x11FU] = 0x01U;
    s8[0x120U] = 0x5EU;
    s8[0x121U] = 0x01U;
    s8[0x122U] = 0x14U;
    s8[0x123U] = 0x0AU;
    s8[0x124U] = 0x05U;
    s8[0x125U] = 0x32U;
    s8[0x128U] = 0x07U;
    s8[0x12CU] = 0x05U;
    s8[0x140U] = 0x01U;
    s8[0x046U] = ((uint8_t)((s8[0x046U] & 0x07U) | 0x18U));
    s8[0x07EU] = ((uint8_t)((s8[0x07EU] & 0x07U) | 0x18U));
    s8[0x0B6U] = ((uint8_t)((s8[0x0B6U] & 0x07U) | 0x18U));
    s8[0x0EEU] = ((uint8_t)((s8[0x0EEU] & 0x07U) | 0x18U));
    s8[0x126U] = ((uint8_t)((s8[0x126U] & 0x07U) | 0x18U));
    s8[0x12DU] = ((uint8_t)((s8[0x12DU] & 0xFCU) | 0x02U));
}
/**
 * @brief Persist g_settings to flash page 0x0800B800 if dirty flag is set.
 * Address: 0x08032650
 */
void Flash_SaveIfDirty(void)
{
#ifdef TC22_DRY_RUN_HEATER_DISABLED
    g_settings_dirty_flag = 0U;
    return;
#else
    if (g_settings_dirty_flag == 0U) {
        return;
    }

    __asm volatile ("cpsid i");
    Heater_EmergencyOff(0U);
    Flash_Unlock();
    Flash_ErasePage(SETTINGS_FLASH_ADDR);

    const volatile uint16_t *src = (const volatile uint16_t *)0x20000430U;
    uint32_t dst = SETTINGS_FLASH_ADDR;
    for (uint32_t i = 0U; i < SETTINGS_HALFWORDS; i++) {
        Flash_ProgramHalfWord(dst, src[i]);
        dst += 2U;
    }

    g_settings_dirty_flag = 0U;
    __asm volatile ("cpsie i");
#endif
}

/**
 * @brief Mark settings as dirty so Task_ControlLoop flushes them to flash.
 * Address: 0x08032690
 */
void Flash_MarkDirty(void)
{
    g_settings_dirty_flag = 1U;
}

/**
 * @brief Erase all flash option bytes.
 * Address: 0x08032F2A
 */
void Flash_EraseOptionBytes(void)
{
    uint16_t rdp = ((FLASH_OBR & 0x02U) != 0U) ? 0x0000U : 0x00A5U;
    uint8_t status = Flash_WaitForLastOperation(0x000FFFFFU);
    if (status == 4U) {
        FLASH_OPTKEYR = 0x45670123U;
        FLASH_OPTKEYR = 0xCDEF89ABU;
        FLASH_CR |= 0x20U;
        FLASH_CR |= 0x40U;
        status = Flash_WaitForLastOperation(0x000FFFFFU);
        if (status == 4U) {
            FLASH_CR &= 0x1FDFU;
            FLASH_CR |= 0x10U;
            *(volatile uint16_t *)OB_BASE = rdp;
            status = Flash_WaitForLastOperation(0x0000FFFFU);
        }
        if (status != 5U) {
            FLASH_CR &= 0x1FEFU;
        }
    }
}

/**
 * @brief Enable write protection for specified flash pages (WRP0..WRP3).
 * Address: 0x08032FDA
 */
void Flash_OptionByteProgram(uint16_t pages_lo)
{
    uint32_t wrp = ~((uint32_t)pages_lo);
    uint8_t wrp0 = (uint8_t)(wrp & 0xFFU);
    uint8_t wrp1 = (uint8_t)((wrp >> 8) & 0xFFU);
    uint8_t wrp2 = (uint8_t)((wrp >> 16) & 0xFFU);
    uint8_t wrp3 = (uint8_t)((wrp >> 24) & 0xFFU);

    uint8_t status = Flash_WaitForLastOperation(0x0000FFFFU);
    if (status != 4U) {
        return;
    }
    FLASH_OPTKEYR = 0x45670123U;
    FLASH_OPTKEYR = 0xCDEF89ABU;
    FLASH_CR |= 0x10U;
    if (wrp0 != 0xFFU) {
        *(volatile uint16_t *)(OB_BASE + 8U) = wrp0;
        status = Flash_WaitForLastOperation(0x0000FFFFU);
    }
    if (status == 4U && wrp1 != 0xFFU) {
        *(volatile uint16_t *)(OB_BASE + 10U) = wrp1;
        status = Flash_WaitForLastOperation(0x0000FFFFU);
    }
    if (status == 4U && wrp2 != 0xFFU) {
        *(volatile uint16_t *)(OB_BASE + 12U) = wrp2;
        status = Flash_WaitForLastOperation(0x0000FFFFU);
    }
    if (status == 4U && wrp3 != 0xFFU) {
        *(volatile uint16_t *)(OB_BASE + 14U) = wrp3;
        status = Flash_WaitForLastOperation(0x0000FFFFU);
    }
    if (status != 5U) {
        FLASH_CR &= 0x1FEFU;
    }
}

/**
 * @brief Enable or disable Flash readout protection (RDP).
 * Address: 0x08033072
 */
void Flash_OptionByteRead(uint8_t enable)
{
    uint8_t status = Flash_WaitForLastOperation(0x000FFFFFU);
    if (status != 4U) {
        return;
    }
    FLASH_OPTKEYR = 0x45670123U;
    FLASH_OPTKEYR = 0xCDEF89ABU;
    FLASH_CR |= 0x20U;
    FLASH_CR |= 0x40U;
    status = Flash_WaitForLastOperation(0x000FFFFFU);
    if (status == 4U) {
        FLASH_CR &= 0x1FDFU;
        FLASH_CR |= 0x10U;
        *(volatile uint16_t *)OB_BASE = (enable != 0U) ? 0x0000U : 0x00A5U;
        status = Flash_WaitForLastOperation(0x000FFFFFU);
        if (status != 5U) {
            FLASH_CR &= 0x1FEFU;
        }
    } else if (status != 5U) {
        FLASH_CR &= 0x1FDFU;
    }
}
