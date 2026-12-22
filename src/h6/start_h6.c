/*
 * StormAGA H6 bare-metal platform memory mapping.
 * Derived from upstream Emu68 src/virt/start_virt.c under MPL-2.0.
 * R01 test performs no device-clock or NAND writes.
 */
#include <stdint.h>
#include "A64.h"
#include "config.h"
#include "mmu.h"
#include "support.h"

void h6_video_map_registers(void);
void platform_init()
{
    /* Physical UART0 is not Amiga RAM and must never become cacheable. */
    mmu_map(0x05000000UL,0x05000000UL,0x00001000UL,
            MMU_ACCESS | MMU_NS | MMU_ATTR_DEVICE,0);
#ifdef EMU68_H6_USB_MMIO
    /* USB0 and USB3 shared EHCI/OHCI pages and CCU clocks, DEVICE mapping.
     * Read-only diagnostic. Existing U-Boot clock/PHY state left unchanged. */
    mmu_map(0x05100000UL,0x05100000UL,0x00002000UL,
            MMU_ACCESS | MMU_NS | MMU_ATTR_DEVICE,0);
    mmu_map(0x05311000UL,0x05311000UL,0x00001000UL,
            MMU_ACCESS | MMU_NS | MMU_ATTR_DEVICE,0);
    mmu_map(0x03001000UL,0x03001000UL,0x00001000UL,
            MMU_ACCESS | MMU_NS | MMU_ATTR_DEVICE,0);
#endif
#ifdef EMU68_H6_VIDEO_MMIO
    h6_video_map_registers();
#endif
    kprintf("[H6] UART0 MMIO mapped as device at 0x05000000\n");
}
/* H6 native display MMIO: same device-attribute mapping as Pi peripherals. */
void h6_video_map_registers(void)
{
    const uintptr_t ranges[][2] = {
        {0x01000000UL,0x00010000UL}, {0x01100000UL,0x00100000UL},
        {0x03001000UL,0x00001000UL}, {0x06000000UL,0x00020000UL},
        {0x06510000UL,0x00010000UL}
    };
    for (unsigned i=0;i<sizeof(ranges)/sizeof(ranges[0]);++i)
        mmu_map(ranges[i][0],ranges[i][0],ranges[i][1],
                MMU_ACCESS | MMU_NS | MMU_ATTR_DEVICE,0);
}
void h6r09_trace(uint32_t stage,uint32_t data) { (void)stage; (void)data; }
void uart_puts_asm(const char *s) { (void)s; }

void platform_post_init()
{
    /* Reserved for H6 DE3 / USB / SDMMC drivers after on-board tests. */
}

/* Emu68 generic m68k/PPC launch ABI references these framebuffer fields.
 * H6 has NO HDMI framebuffer until DE3/HDMI driver has initialized it. */
void *framebuffer = 0;
uint32_t pitch = 0;
uint32_t fb_width = 0;
uint32_t fb_height = 0;
