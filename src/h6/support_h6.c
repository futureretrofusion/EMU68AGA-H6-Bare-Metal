/*
 * StormAGA / H6: Emu68 target HAL adapted from its upstream virt and
 * Pinebook Pro targets (MPL-2.0).
 * Tanix TX6-P: UART0 0x05000000, Synopsys DW APB / 16550,
 * DT reg-shift 2 and reg-io-width 4, 115200 baud U-Boot console.
 * No GPIO, clock, reset or NAND writes. No interrupt processing yet.
 */
#include <stdint.h>
#include <stdarg.h>
#include "support.h"

#define H6_UART0_BASE 0x05000000UL
#define H6_UART_THR  0x000u
#define H6_UART_LSR  0x014u
#define H6_LSR_THRE  (1u << 5)
static int h6_serial_up;

static void h6_putchar(void *opaque, char chr)
{
    uintptr_t base=(uintptr_t)opaque;
    if (!h6_serial_up) return;
    if(chr=='\n') h6_putchar(opaque,'\r');
    for(unsigned i=0; i<100000u; ++i) {
        /* Endian-converting accesses required: Emu68 runs ARM64 big-endian. */
        if(rd32le(base+H6_UART_LSR) & H6_LSR_THRE) {
            wr32le(base+H6_UART_THR,(uint8_t)chr);
            return;
        }
    }
}
void kprintf(const char * restrict fmt, ...)
{
    va_list ap;
    va_start(ap,fmt);
    vkprintf_pc(h6_putchar,(void *)H6_UART0_BASE,fmt,ap);
    va_end(ap);
}
void vkprintf(const char * restrict fmt,va_list ap)
{
    vkprintf_pc(h6_putchar,(void *)H6_UART0_BASE,fmt,ap);
}
void setup_serial()
{
    /* Keep U-Boot's known-working pinmux, clocks and baud rate unchanged. */
    h6_serial_up=1;
}
bool is_serial_up()
{
    return h6_serial_up!=0;
}
