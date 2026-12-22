/*
 * StormAGA H6 CPU feature preflight.
 * Read-only AArch64 architectural ID registers, no H6 peripheral writes.
 * The upstream Emu68 binary contains CRC32X/W/H/B instructions (src/md5.c),
 * so do not progress to those paths without FEAT_CRC32 on the actual H6 CPU.
 */
#include <stdint.h>
#include "support.h"

int h6_validate_cpu_features(void)
{
    uint64_t midr=0,isar0=0;
    __asm__ volatile("mrs %0, MIDR_EL1":"=r"(midr));
    __asm__ volatile("mrs %0, ID_AA64ISAR0_EL1":"=r"(isar0));
    unsigned crc=(unsigned)((isar0 >> 16) & 15ULL);
    kprintf("[H6 CPU] MIDR_EL1=0x%08x%08x ISAR0=0x%08x%08x CRC32=%d\n",
            (uint32_t)(midr >> 32), (uint32_t)midr,
            (uint32_t)(isar0 >> 32), (uint32_t)isar0,crc);
    if(crc==0u) {
        kprintf("[H6 CPU] FAIL: hardware lacks CRC32, but current Emu68 has CRC instructions.\n");
        return 0;
    }
    kprintf("[H6 CPU] CRC32 extension available; no unsupported CRC executed in diagnostics.\n");
    return 1;
}
