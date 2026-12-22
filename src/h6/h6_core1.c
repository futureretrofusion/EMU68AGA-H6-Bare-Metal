/* SPDX-License-Identifier: MIT
 * Starts CPU1-3 through PSCI (TF-A) with CPU0's own EL1 translation setup.
 * Roles follow EMU68AGA Pi 3: 0 = 68k, 1 = USB, 2 = video, 3 = AGA chipset. */
#include <stdint.h>
#include "support.h"
#include "config.h"
#include "mmu.h"
#include "tlsf.h"
struct core1_boot { uint64_t ttbr0,ttbr1,tcr,mair,sctlr,vbar,sp,entry; };
static struct core1_boot cbs[4] __attribute__((aligned(64)));
extern char h6_core1_entry[];
extern int64_t h6_psci(uint64_t fn,uint64_t a,uint64_t b,uint64_t c);
extern void __vectors_start(void);
__asm__(
"       .text\n       .balign 64\n"
"       .globl h6_core1_entry\n"
"h6_core1_entry:\n"                       /* EL2, MMU off, little endian, x0 = &cb (physical) */
"       mrs x9,CurrentEL\n"
"       cmp x9,#8\n"
"       b.eq 2f\n"
"1:     wfe\n       b 1b\n"
"2:     mrs x9,SCTLR_EL2\n"
"       orr x9,x9,#(1<<25)\n"
"       msr SCTLR_EL2,x9\n"
"       isb\n"
"       mrs x9,MDCR_EL2\n       orr x9,x9,#0x80\n       msr MDCR_EL2,x9\n"
"       mov x9,#3\n             msr CNTHCTL_EL2,x9\n"
"       msr CNTVOFF_EL2,xzr\n"
"       mov x9,#0x33ff\n        msr CPTR_EL2,x9\n"
"       mov x9,#0x80000000\n    msr HCR_EL2,x9\n"
"       mov x9,#0x00300000\n    msr CPACR_EL1,x9\n"
"       ldp x1,x2,[x0,#0]\n     ldp x3,x4,[x0,#16]\n"
"       ldp x5,x6,[x0,#32]\n    ldp x7,x8,[x0,#48]\n"
"       msr TTBR0_EL1,x1\n      msr TTBR1_EL1,x2\n"
"       msr TCR_EL1,x3\n        msr MAIR_EL1,x4\n"
"       msr VBAR_EL1,x6\n       msr SP_EL1,x7\n"
"       msr ELR_EL2,x8\n"
"       mov x9,#0x3c5\n         msr SPSR_EL2,x9\n"
"       ic iallu\n              isb\n"
"       tlbi vmalle1\n          dsb nsh\n            isb\n"
"       msr SCTLR_EL1,x5\n      isb\n"
"       eret\n"
"       .balign 16\n       .globl h6_psci\n"
"h6_psci:\n"                              /* SMCCC may clobber x0-x17 */
"       stp x29,x30,[sp,#-64]!\n"
"       stp x12,x13,[sp,#16]\n  stp x14,x15,[sp,#32]\n  stp x16,x17,[sp,#48]\n"
"       smc #0\n"
"       ldp x12,x13,[sp,#16]\n  ldp x14,x15,[sp,#32]\n  ldp x16,x17,[sp,#48]\n"
"       ldp x29,x30,[sp],#64\n  ret\n");

int h6_core_launch(unsigned cpu,void (*fn)(void),volatile uint32_t *alive)
{
    struct core1_boot *cb=&cbs[cpu&3u];
    const uint64_t ssz=65536; uint8_t *st=(uint8_t*)tlsf_malloc_aligned(tlsf,ssz,4096u);
    if(!st)return -1;
    __asm__ volatile("mrs %0,TTBR0_EL1":"=r"(cb->ttbr0)); __asm__ volatile("mrs %0,TTBR1_EL1":"=r"(cb->ttbr1));
    __asm__ volatile("mrs %0,TCR_EL1":"=r"(cb->tcr));     __asm__ volatile("mrs %0,MAIR_EL1":"=r"(cb->mair));
    __asm__ volatile("mrs %0,SCTLR_EL1":"=r"(cb->sctlr));
    cb->vbar=(uintptr_t)&__vectors_start; cb->sp=(uintptr_t)st+ssz; cb->entry=(uintptr_t)fn;
    arm_flush_cache((uintptr_t)cb,sizeof(*cb)); arm_flush_cache((uintptr_t)h6_core1_entry,256);
    __asm__ volatile("dsb sy; isb");
    const int64_t r=h6_psci(0xc4000003u,cpu,mmu_virt2phys((uintptr_t)h6_core1_entry),mmu_virt2phys((uintptr_t)cb));
    if(r)return (int)r;
    uint64_t f,t,e; __asm__ volatile("mrs %0,cntfrq_el0":"=r"(f)); __asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(e)); e+=f/4u;
    do{ if(*alive)return 0; __asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(t)); }while(t<e);
    return -2;
}
