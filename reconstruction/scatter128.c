/* Stock scatter initialization algorithms, recovered from instructions.
 * The stock ABI takes its static base in R9; these testable C entry points
 * receive that value explicitly as the second argument. Not linked into the
 * application until the reset/table/relocation path is recovered as a whole.
 */
#include <stdint.h>

/* 0x0802b69e..0x0802b6d8. Each record is length,destination, terminated by
 * zero length. Valid stock records have length >=4. Odd destinations are
 * relative to static_base with the flag bit removed.
 */
const uint32_t *r128_scatter_zero(const uint32_t *record, uintptr_t static_base)
{
    for (;;) {
        uint32_t length = *record++;
        if (!length) return record;
        uintptr_t destination = *record++;
        if (destination & 1U) destination += static_base - 1U;
        do {
            length -= 4U;
            *(volatile uint32_t *)destination = 0;
            destination += 4U;
        } while (length >= 4U);
        if (length & 2U) {
            *(volatile uint16_t *)destination = 0;
            destination += 2U;
        }
        if (length & 1U) *(volatile uint8_t *)destination = 0;
    }
}

/* 0x08037910..0x08037988. Record: source relative offset, twice the compressed
 * length plus destination-relative flag, destination. Literal runs precede
 * optional overlapping back-references. The caller owns valid bounds.
 */
const uint32_t *r128_scatter_decompress(const uint32_t *record, uintptr_t static_base)
{
    const uint8_t *source = (const uint8_t *)record + record[0];
    const uint8_t *end = source + (record[1] >> 1);
    uint8_t *destination = (uint8_t *)(uintptr_t)record[2];
    if (record[1] & 1U) destination += static_base;
    while (source != end) {
        uint32_t control = *source++;
        uint32_t literals = control & 3U;
        if (!literals) literals = *source++ + 3U;
        uint32_t matches = control >> 4;
        if (matches == 15U) matches = *source++ + 15U;
        while (--literals) *destination++ = *source++;
        if (matches) {
            uint32_t distance = *source++;
            uint32_t high = (control >> 2) & 3U;
            if (high == 3U) high = *source++;
            distance += high << 8;
            uint8_t *previous = destination - distance;
            matches += 2U;
            /* The BEQ at 0x08037950 tests the count from ADDS, not the
             * intervening non-flag-setting address ADD. Token counts here
             * are 3..272, so the copy always runs. */
            do { *destination++ = *previous++; } while (--matches);
        }
    }
    return record + 3;
}
