/*
    Copyright © 2019-2025 Michal Schulz <michal.schulz@gmx.de>
    https://github.com/michalsc

    This Source Code Form is subject to the terms of the
    Mozilla Public License, v. 2.0. If a copy of the MPL was not distributed
    with this file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

#include <M68k.h>
#include <support.h>
#include <config.h>
#include <arm_neon.h>

#include "disasm.h"
#include "RegisterMapping.h"

#ifdef PISTORM_CLASSIC
#define PS_PROTOCOL_IMPL
#include "pistorm/ps_protocol.h"
#endif

register uint64_t (*ARMCode)() __asm__("x12");
extern uint32_t EPOCH;
#ifdef H6_TRACE
static uint32_t h6_blocks;
uint32_t h6_r47_ring[4096] __attribute__((aligned(4096)));
static inline void r47_put(uint32_t *p,uint32_t v){
    *p=v; __asm__ volatile("dc cvac,%0"::"r"(p):"memory");
}
static inline void r47_init(void){
    if(h6_r47_ring[0]==0x52343752u)return;
    extern uintptr_t mmu_virt2phys(uintptr_t);
    for(unsigned i=1;i<2048;i++)h6_r47_ring[i]=0;  /* 2048.. = HDMI snapshot, kept */
    h6_r47_ring[0]=0x52343752u;
    for(unsigned i=0;i<2048;i+=16)__asm__ volatile("dc cvac,%0"::"r"(&h6_r47_ring[i]):"memory");
    volatile uint32_t *gp=(volatile uint32_t*)0x07000100UL;
    gp[5]=__builtin_bswap32((uint32_t)mmu_virt2phys((uintptr_t)h6_r47_ring));
    __asm__ volatile("dsb sy":::"memory");
}
static inline void h6_record_pc(uint32_t pc){
    r47_init();
    uint32_t i=h6_r47_ring[1];
    r47_put(&h6_r47_ring[16+(i&511u)],pc);
    r47_put(&h6_r47_ring[1],i+1u);
    if(pc && !(h6_blocks++ & 4095u)){
        volatile uint32_t *gp=(volatile uint32_t*)0x07000100UL;
        gp[6]=__builtin_bswap32(pc);
        if(__builtin_bswap32(gp[7])==0x46000016u)gp[7]=__builtin_bswap32(0x4600001au);
        __asm__ volatile("dsb sy":::"memory");
    }
}
void h6_record_io(uint32_t a,uint32_t flags,uint32_t v){
    r47_init();
    uint32_t i=h6_r47_ring[2];
    r47_put(&h6_r47_ring[528+2u*(i&511u)],a|flags);
    r47_put(&h6_r47_ring[529+2u*(i&511u)],v);
    r47_put(&h6_r47_ring[2],i+1u);
}
static inline void h6_record_irq(uint32_t ipl,uint32_t newpc){
    r47_put(&h6_r47_ring[3],h6_r47_ring[3]+1u);
    h6_record_pc(0xE0000000u|ipl);
    h6_record_pc(newpc);
}
static inline void h6_record_exit(void){
    r47_init();
    uint32_t i=h6_r47_ring[1],last=0;
    for(unsigned k=1;k<=512u && !last;k++){uint32_t v=h6_r47_ring[16+((i-k)&511u)]; if(v && v<0xE0000000u)last=v;}
    volatile uint32_t *gp=(volatile uint32_t*)0x07000100UL;
    gp[6]=__builtin_bswap32(last);
    __asm__ volatile("dsb sy":::"memory");
}

#else
/* R55: tracing costs a DRAM write-back per JIT block; compiled out unless H6_TRACE. */
#define h6_record_pc(pc) ((void)0)
#define h6_record_irq(l,p) ((void)0)
#define h6_record_exit() ((void)0)
void h6_record_io(uint32_t a,uint32_t f,uint32_t v){ (void)a;(void)f;(void)v; }
#endif
/* R56: with CPU3 running the chipset, CPU0 only READS ctx->INTF here. The flag is
 * written by CPU3 when the level changes and by h6_io() after a register write, so
 * its cache line stays shared. The fallback for one core still polls the clock. */
extern uint64_t h6_next_tick;
extern volatile int *h6_ipl_ptr;
extern uint32_t h6_last_pc;
extern const volatile int h6_dual;
extern int h6_ipl(void);
static __attribute__((noinline)) int h6_poll_single(void)
{
    static uint32_t n;
    if(++n&7u)return *h6_ipl_ptr;
    uint64_t t;
    __asm__ volatile("mrs %0,cntpct_el0":"=r"(t));
    return t<h6_next_tick?*h6_ipl_ptr:h6_ipl();
}
#define H6_POLL(ctx) do{ if(unlikely(!h6_dual))(ctx)->INTF.IPL=h6_poll_single(); }while(0)
extern void M68K_RaiseTraceException(void);

#if 0
static inline uint32_t getLastPC()
{
    uint32_t lastPC;
    __asm__ volatile("mov %w0, "CTX_LAST_PC_ASM"":"=r"(lastPC));
    return lastPC;
}
#endif

static inline struct M68KState *getCTX()
{
    struct M68KState *ctx;
    __asm__ volatile("mov %0, "CTX_POINTER_ASM:"=r"(ctx));
    return ctx;
}

static inline void setCTX(struct M68KState *ctx)
{
    __asm__ volatile("mov "CTX_POINTER_ASM",%0"::"r"(ctx));
}

static inline void setLastPC(uint32_t pc)
{
    __asm__ volatile("mov "CTX_LAST_PC_ASM", %w0": :"r"(pc));
}

extern struct List ICache[EMU68_HASHSIZE];
//void M68K_LoadContext(struct M68KState *ctx);
//void M68K_SaveContext(struct M68KState *ctx);
void M68K_PrintContext(struct M68KState *ctx);

void M68K_LoadContext(struct M68KState *ctx)
{
    setCTX(ctx);

    uint32x4_t tmp = vdupq_n_u32(0);
    tmp = vsetq_lane_u32(ctx->CACR, tmp, 0);
    tmp = vsetq_lane_u32(ctx->USP.u32, tmp, 1);
    tmp = vsetq_lane_u32(ctx->ISP.u32, tmp, 2);
    tmp = vsetq_lane_u32(ctx->MSP.u32, tmp, 3);
    reserved_reg_q21 = vreinterpretq_u64_u32(tmp);

    reserved_reg_q20 = vsetq_lane_u64(ctx->INSN_COUNT, reserved_reg_q20, 0);

    reserved_reg_q19 = vreinterpretq_u64_u32(vsetq_lane_u32(ctx->FPSR, vreinterpretq_u32_u64(reserved_reg_q19), 0));
    reserved_reg_q19 = vreinterpretq_u64_u32(vsetq_lane_u32(ctx->FPIAR, vreinterpretq_u32_u64(reserved_reg_q19), 1));
    reserved_reg_q19 = vreinterpretq_u64_u16(vsetq_lane_u16(ctx->FPCR, vreinterpretq_u16_u64(reserved_reg_q19), 4));
    reserved_reg_q19 = vreinterpretq_u64_u16(vsetq_lane_u16(swapVC(ctx->SR), vreinterpretq_u16_u64(reserved_reg_q19), 5));

    PC = ctx->PC;

    D0 = ctx->D[0].u32; D1 = ctx->D[1].u32;
    D2 = ctx->D[2].u32; D3 = ctx->D[3].u32;
    D4 = ctx->D[4].u32; D5 = ctx->D[5].u32;
    D6 = ctx->D[6].u32; D7 = ctx->D[7].u32;

    A0 = ctx->A[0].u32; A1 = ctx->A[1].u32;
    A2 = ctx->A[2].u32; A3 = ctx->A[3].u32;
    A4 = ctx->A[4].u32; A5 = ctx->A[5].u32;
    A6 = ctx->A[6].u32; A7 = ctx->A[7].u32;

    FP0 = ctx->FP[0].d; FP1 = ctx->FP[1].d;
    FP2 = ctx->FP[2].d; FP3 = ctx->FP[3].d;
    FP4 = ctx->FP[4].d; FP5 = ctx->FP[5].d;
    FP6 = ctx->FP[6].d; FP7 = ctx->FP[7].d;

    if (ctx->SR & SR_S) {
        if (ctx->SR & SR_M) {
            A7 = ctx->MSP.u32;
        } else {
            A7 = ctx->ISP.u32;
        }
    } else {
        A7 = ctx->USP.u32;
    }
}

void M68K_SaveContext(struct M68KState *ctx)
{
    ctx->CACR = vgetq_lane_u32(vreinterpretq_u32_u64(reserved_reg_q21), 0);
    ctx->INSN_COUNT = vgetq_lane_u64(reserved_reg_q20, 0);
    ctx->FPSR = vgetq_lane_u32(vreinterpretq_u32_u64(reserved_reg_q19), 0);
    ctx->FPIAR = vgetq_lane_u32(vreinterpretq_u32_u64(reserved_reg_q19), 1);
    ctx->FPCR = vgetq_lane_u16(vreinterpretq_u16_u64(reserved_reg_q19), 4);
    ctx->SR = swapVC(vgetq_lane_u16(vreinterpretq_u16_u64(reserved_reg_q19), 5));
    
    ctx->PC = PC;

    ctx->D[0].u32 = D0; ctx->D[1].u32 = D1;
    ctx->D[2].u32 = D2; ctx->D[3].u32 = D3;
    ctx->D[4].u32 = D4; ctx->D[5].u32 = D5;
    ctx->D[6].u32 = D6; ctx->D[7].u32 = D7;

    ctx->A[0].u32 = A0; ctx->A[1].u32 = A1;
    ctx->A[2].u32 = A2; ctx->A[3].u32 = A3;
    ctx->A[4].u32 = A4; ctx->A[5].u32 = A5;
    ctx->A[6].u32 = A6; ctx->A[7].u32 = A7;

    ctx->FP[0].d = FP0; ctx->FP[1].d = FP1;
    ctx->FP[2].d = FP2; ctx->FP[3].d = FP3;
    ctx->FP[4].d = FP4; ctx->FP[5].d = FP5;
    ctx->FP[6].d = FP6; ctx->FP[7].d = FP7;

    if (ctx->SR & SR_S) {
        if (ctx->SR & SR_M) {
            ctx->MSP.u32 = A7;
            ctx->ISP.u32 = vgetq_lane_u32(vreinterpretq_u32_u64(reserved_reg_q21), 2);
        } else {
            ctx->ISP.u32 = A7;
            ctx->MSP.u32 = vgetq_lane_u32(vreinterpretq_u32_u64(reserved_reg_q21), 3);
        }
        ctx->USP.u32 = vgetq_lane_u32(vreinterpretq_u32_u64(reserved_reg_q21), 1);
    } else {
        ctx->USP.u32 = A7;
        ctx->ISP.u32 = vgetq_lane_u32(vreinterpretq_u32_u64(reserved_reg_q21), 2);
        ctx->MSP.u32 = vgetq_lane_u32(vreinterpretq_u32_u64(reserved_reg_q21), 3);
    }
} 

struct Entry {
    uintptr_t m68k;
    uint32_t *arm;
};

struct LRU {
    uint64_t        alloc[EMU68_LRU_SET_COUNT];
    struct Entry    cache[EMU68_LRU_WAY_COUNT * EMU68_LRU_SET_COUNT];
} __attribute__((aligned(64)));

static struct LRU LRU;

static_assert((EMU68_LRU_SET_COUNT * sizeof(uint64_t)) % 64 == 0,
              "cache[] must land on its own cache line");
static_assert((EMU68_LRU_WAY_COUNT * sizeof(struct Entry)) % 64 == 0,
              "each set must fit in whole cache lines");

#define ADDR_2_SET(addr) (((addr) >> 2) % EMU68_LRU_SET_COUNT)
#define ALLOC_MASK (((1ULL << EMU68_LRU_WAY_COUNT) - 1) << (sizeof(LRU.alloc[0]) * 8 - EMU68_LRU_WAY_COUNT))
#define ALLOC_TOP_BIT (1ULL << (sizeof(LRU.alloc[0]) * 8 - 1))

static uint32_t* LRU_FindBlock(struct LRU *lru, uint32_t address)
{
    const uint32_t set = ADDR_2_SET(address);
    struct Entry *e = &lru->cache[set * EMU68_LRU_WAY_COUNT];
    uint64_t mask = ALLOC_TOP_BIT;
    
    for (int i=0; i < EMU68_LRU_WAY_COUNT; i++, mask >>= 1)
    {
        if (likely(e[i].m68k == address))
        {
            /* Tell CPU we are going to execute the code soon, give it time to prefetch eventually */
            asm volatile ("prfm plil1keep, [%0]"::"r"(e[i].arm));

            uint64_t current = lru->alloc[set] & ~mask; 
            if ((current & ALLOC_MASK) == 0) current = ~mask;
            lru->alloc[set] = current;
            
            return e[i].arm;
        }
    }

    return NULL;
}

void LRU_InvalidateByARMAddress(uint32_t *addr)
{
    for (int i = 0; i < EMU68_LRU_SET_COUNT * EMU68_LRU_WAY_COUNT; i++)
    {
        if (LRU.cache[i].arm == addr)
        {
            const uint32_t set = i / EMU68_LRU_WAY_COUNT;
            const uint32_t way = i % EMU68_LRU_WAY_COUNT;

            LRU.cache[i].arm = (void*)-1;
            LRU.cache[i].m68k = -1;
            
            LRU.alloc[set] |= (ALLOC_TOP_BIT >> way);
//            break;
        }
    }
}

void LRU_InvalidateByM68kAddress(uint32_t addr)
{
    const uint32_t set = ADDR_2_SET(addr);
    struct Entry *e = &LRU.cache[set * EMU68_LRU_WAY_COUNT];

    for (int i = 0; i < EMU68_LRU_WAY_COUNT; i++)
    {
        if (e[i].m68k == addr)
        {
            e[i].arm= (void*)-1;
            e[i].m68k = -1;
            LRU.alloc[set] |= (ALLOC_TOP_BIT >> i);
//            break;
        }
    }
}

void LRU_InvalidateAll()
{
    for (int i = 0; i < EMU68_LRU_SET_COUNT * EMU68_LRU_WAY_COUNT; i++)
    {
        LRU.cache[i].m68k = -1;
        LRU.cache[i].arm = (void*)-1;
    }

    for (int i = 0; i < EMU68_LRU_SET_COUNT; i++)
    {
        LRU.alloc[i] = -1;
    }
}

void LRU_InsertBlock(struct LRU *lru, struct M68KTranslationUnit *unit)
{
    const uint32_t set = ADDR_2_SET(unit->mt_M68kAddress);
    struct Entry *e = &lru->cache[set * EMU68_LRU_WAY_COUNT];
    int loc = __builtin_clzl(lru->alloc[set]);
    uint64_t mask = ALLOC_TOP_BIT >> loc;

    // Insert new entry
    e[loc].m68k = unit->mt_M68kAddress;
    e[loc].arm = unit->mt_ARMEntryPoint;

    // Touch the last used
    uint64_t current = lru->alloc[set] & ~mask; 
    if ((current & ALLOC_MASK) == 0) current = ~mask;
    lru->alloc[set] = current;
}

static uint32_t* FindUnitQuick(struct LRU *lru, struct List *icache, struct M68KState *ctx)
{
    struct M68KTranslationUnit *candidateUnit = NULL;

#if EMU68_USE_LRU
    uint32_t *code = LRU_FindBlock(lru, PC);

    if (likely(code != NULL)) {
        return code;
    }
#endif

    union {
        struct Node * node;
        struct M68KTranslationUnit * unit;
    } un;

    union {
        struct {
            uint32_t    mt_Epoch;           /* 16: 2 x 4 bytes - first 32-bit epoch incremented after every cache flush */
            uint32_t    mt_M68kAddress;     /*                   followed by 32-bit m68k entry address */
        };
        uint64_t        mt_Key;             /*     1 x 8 bytes - match key, the two above combined */
    } u;

    u.mt_Epoch = EPOCH;
    u.mt_M68kAddress = PC;

    uint64_t key = u.mt_Key;

    /* Perform search */
    uint32_t hash = (PC >> EMU68_HASHSHIFT) & EMU68_HASHMASK;
    struct List *bucket = &icache[hash];

    /* Go through the list of translated units */
    ForeachNode(bucket, un.node)
    {
        /* Check if unit is found */
        if (un.unit->mt_Key == key)
        {
            /* Tell CPU we are going to execute the code soon, give it time to prefetch eventually */
            asm volatile ("prfm plil1keep, [%0]"::"r"(un.unit->mt_ARMEntryPoint));

            /* Node was found and it was not the first one in the bucket, move it to the top now */
            if (bucket->lh_Head.ln_Next != un.node) {
                REMOVE(un.node);
                ADDHEAD(bucket, un.node);
            }

#if EMU68_USE_LRU
            LRU_InsertBlock(lru, un.unit);
#endif
            return (void*)un.unit->mt_ARMEntryPoint;
        } else if (un.unit->mt_M68kAddress == u.mt_M68kAddress) {
            /* 
                The code from current epoch was not found, but there is a code with right entry point 
                from previous epoch. Remember it for later.
            */
            candidateUnit = un.unit;
        }
    }

    /* No suitable translation was found, but there is a candidate with wrong EPOCH. Verify it now. */
    M68K_SaveContext(ctx);

    if (candidateUnit != NULL) {
        candidateUnit = M68K_VerifyUnit(candidateUnit);

        /* 
            If the unit is still there after verification, it was valid and has now updated EPOCH.
            Insert it into LRU and return ARM entry point.
        */
        if (candidateUnit != NULL) {
            /* Prefetch first, during prefetch we will insert the entry into LRU */
            asm volatile ("prfm plil1keep, [%0]"::"r"(candidateUnit->mt_ARMEntryPoint));
            LRU_InsertBlock(lru, candidateUnit);
            M68K_LoadContext(ctx);
            return candidateUnit->mt_ARMEntryPoint;
        }
    }

    /* Nothing found. Save context and fall back to new translation then. */
    return NULL;
}

static inline struct M68KTranslationUnit *FindUnitNoLRU(struct List *icache)
{
    union {
        struct Node * node;
        struct M68KTranslationUnit * unit;
    } un;

    /* Perform search */
    uint32_t hash = (PC >> EMU68_HASHSHIFT) & EMU68_HASHMASK;
    struct List *bucket = &icache[hash];

    /* Go through the list of translated units */
    ForeachNode(bucket, un.node)
    {
        /* Check if unit is found */
        if (un.unit->mt_M68kAddress == PC)
        {
            /* Tell CPU we are going to execute the code soon, give it time to prefetch eventually */
            asm volatile ("prfm plil1keep, [%0]"::"r"(un.unit->mt_ARMEntryPoint));

            /* Node was found and it was not the first one in the bucket, move it to the top now */
            if (bucket->lh_Head.ln_Next != un.node) {
                REMOVE(un.node);
                ADDHEAD(bucket, un.node);
            }

            return un.unit;
        }
    }

    return NULL;
}

#ifdef PISTORM_CLASSIC

extern volatile unsigned char bus_lock;

static inline int GetIPLLevel()
{
    volatile uint32_t *gpio = (void *)0xf2200000;

    *(gpio + 7) = LE32(REG_STATUS << PIN_A0);
    *(gpio + 7) = LE32(1 << PIN_RD);
    *(gpio + 7) = LE32(1 << PIN_RD);
    *(gpio + 7) = LE32(1 << PIN_RD);
    *(gpio + 7) = LE32(1 << PIN_RD);

    unsigned int value = LE32(*(gpio + 13));

    *(gpio + 10) = LE32(0xffffec);

    return (value >> 21) & 7;
}

#else
extern int h6_ipl(void);
static inline int GetIPLLevel() { return h6_ipl(); }
#endif

uint32_t jit_default[3];
extern void h6_pace_switch(void);
extern volatile uint32_t h6_slow_ticks;
extern void h6_slow_set(uint32_t hz);
void ProcessIRQ(struct M68KState *ctx)
{
    if (unlikely(ctx->INTF.SLOW))
    {
        uint64_t t, e;
        ctx->INTF.SLOW = 0;
        __asm__ volatile("isb; mrs %0, cntpct_el0":"=r"(e));
        /* R75: with the wrapper's settings the bus sets the pace already. Idling a share of that time as well
         * made SC + NOTURBO games (Shadow of the Beast) about three times slower than on a Pi 3. */
        { extern volatile int h6_paced; if (!h6_paced) e += h6_slow_ticks; }
        do { __asm__ volatile("isb; mrs %0, cntpct_el0":"=r"(t)); } while (t < e);
        h6_pace_switch();
        if (ctx->INT64 == 0) return;
    }
    h6_last_pc=PC;
    uint32_t SR, SRcopy;
    int level = 0;
    uint32_t vector;
    uint32_t vbr;
    if (unlikely(ctx->INTF.RESET))
    {
        /* Reboot key: reset the machine as the 68k RESET instruction does, then start from the vectors
         * at 0, where the ROM is mapped again. Kickstart switches the caches itself. */
        extern void h6_reset_asm(void);
        ctx->INTF.RESET = 0;
        h6_slow_set(0);
        /* a game left this way never gets to undo its EmuControl settings */
        ctx->JIT_CONTROL = jit_default[0];
        ctx->JIT_CONTROL2 = jit_default[1];
        ctx->JIT_SOFTFLUSH_THRESH = jit_default[2];
        h6_reset_asm();
        ctx->VBR = 0;
        setSR(SR_S | SR_IPL);
        __asm__ volatile("ldr %w0, [%1]":"=r"(A7):"r"(0ULL));
        __asm__ volatile("ldr %w0, [%1]":"=r"(PC):"r"(4ULL));
        return;
    }

    /* Find out requested IPL level based on ARM state and real IPL line */
    if (ctx->INTF.ARM_err)
    {
        level = 7;
        ctx->INTF.ARM_err = 0;
    }
    else
    {
        /* Assert one of external interrupts if ARM or PPC flag was active */
        if (ctx->INTF.ARM)
        {
            level = 6;
        }
        else if (ctx->INTF.PPC)
        {
            level = 2;
        }

        /* Now, if Higher-level interrupt was coming from Paula, report it */
#if defined(PISTORM)
        /* On PiStorm32 IPL level is obtained by second CPU core from the GPIO directly */
        if (ctx->INTF.IPL > level)
        {
            level = ctx->INTF.IPL;
        }
#else
        /* On classic pistorm we need to obtain IPL from PiStorm status register */
        if (ctx->INTF.IPL)
        {
            int ipl_level;

#if PISTORM_WRITE_BUFFER
            while(__atomic_test_and_set(&bus_lock, __ATOMIC_ACQUIRE)) { __asm__ volatile("yield"); }
#endif

            ipl_level = GetIPLLevel();

#if PISTORM_WRITE_BUFFER
            __atomic_clear(&bus_lock, __ATOMIC_RELEASE);
#endif
            /* Obtained IPL level higher than until now detected? */
            if (ipl_level > level)
            {
                level = ipl_level;
            }
        }           
#endif
    }

    /* Get SR and test the IPL mask value */
    SR = getSR();

    int IPL_mask = (SR & SR_IPL) >> SRB_IPL;

    /* Any unmasked interrupts? Proceess them */
    if (level == 7 || level > IPL_mask)
    {
        if (likely((SR & SR_S) == 0))
        {
            /* If we are not yet in supervisor mode, the USP needs to be updated */
            __asm__ volatile("mov "REG_USP_ASM", %w0": :"r"(A7));

            /* Load eiter ISP or MSP */
            if (unlikely((SR & SR_M) != 0))
            {
                __asm__ volatile("mov %w0, "REG_MSP_ASM:"=r"(A7));
            }
            else
            {
                __asm__ volatile("mov %w0, "REG_ISP_ASM:"=r"(A7));
            }
        }
        
        SRcopy = SR;
        /* Swap C and V flags in the copy */
        if ((SRcopy & 3) != 0 && (SRcopy & 3) != 3)
        SRcopy ^= 3;
        vector = 0x60 + (level << 2);

        /* Set supervisor mode */
        SR |= SR_S;

        /* Clear Trace mode */
        SR &= ~(SR_T0 | SR_T1);

        /* Insert current level into SR */
        SR &= ~SR_IPL;
        SR |= ((level & 7) << SRB_IPL);

        /* Push exception frame */
        __asm__ volatile("strh %w1, [%0, #-8]!":"+r"(A7):"r"(SRcopy));
        __asm__ volatile("str %w1, [%0, #2]": :"r"(A7),"r"(PC));
        __asm__ volatile("strh %w1, [%0, #6]": :"r"(A7),"r"(vector));

        /* Set SR */
        setSR(SR);

        /* Get VBR */
        vbr = ctx->VBR;

        /* Load PC */
        __asm__ volatile("ldr %w0, [%1, %2]":"=r"(PC):"r"(vbr),"r"(vector)); 
    }
}

void InterpreterLoop()
{
    struct M68KState *ctx = getCTX();

    /* Prepare vector 0; 1 which gets added to the INSN_COUNTER after every executed instruction */
    asm volatile("mov v22.d[1], xzr\n\tmov v22.d[0], %0"::"r"(1));

    /* ARMCode pointer misused - it will hold interpreter jump table instead */
    extern INTERPRET_Function __interpreter_jumptable_start __attribute__((aligned(4096)));
    ARMCode = (uint64_t (*)())&__interpreter_jumptable_start;

    /* 
        Endless lope will break if and only if ARMCode pointer (register w12) 
        will be reset to NULL. This can happen in interpreter e.g. as a result 
        of writing to CACR.
    */
    do
    {
#if !defined(PISTORM_ANY_MODEL) && !defined(EMU68_H6)
        if (unlikely(PC == 0)) {
            return;
        }
#endif
        /* 
            Small "improved" version of code below, saves register shuffling 
            done by gcc which does not handle the global register variables well
        */
        uint32_t opcode;
        void (*code)(uint32_t);
        asm volatile(
            "ldrh	%w0, [%2]\n\t"
            "ldr	%1, [%3, %w0, uxtw #3]\n\t"
            :"=r"(opcode), "=r"(code), "+r"(PC), "+r"(ARMCode)
        );
        code(opcode);

        /* Increase instruction counter */
        reserved_reg_q20 = vaddq_u64(reserved_reg_q20, reserved_reg_q22);

        H6_POLL(ctx);
        /* Check if any interrupts are pending, modify PC and stack if necessary */
        if (unlikely(ctx->INT64 != 0))
        {
            ProcessIRQ(ctx);
            h6_record_irq(ctx->INTF.IPL,PC);
        }
    } while(likely(ARMCode != NULL));
}

void TraceInterpreterLoop()
{
    struct M68KState *ctx = getCTX();

    /* Prepare vector 0; 1 which gets added to the INSN_COUNTER after every executed instruction */
    asm volatile("mov v22.d[1], xzr\n\tmov v22.d[0], %0"::"r"(1));

    /* ARMCode pointer misused - it will hold interpreter jump table instead */
    extern INTERPRET_Function __interpreter_jumptable_start __attribute__((aligned(4096)));
    ARMCode = (uint64_t (*)())&__interpreter_jumptable_start;

    /*
        Same as InterpreterLoop(), but additionally tracks whether the executed
        instruction was a "change of flow" instruction (globals.trace_branch_flag) and,
        depending on the T0/T1 trace bits, raises the trace exception after each
        instruction (T1) or only after a change-of-flow instruction (T0 alone,
        per the 68020/030/040 "trace on change of flow" mode).
    */
    do
    {
#if !defined(PISTORM_ANY_MODEL) && !defined(EMU68_H6)
        if (unlikely(PC == 0)) {
            return;
        }
#endif
        globals.trace_branch_flag = false;

        uint32_t opcode;
        void (*code)(uint32_t);
        asm volatile(
            "ldrh	%w0, [%2]\n\t"
            "ldr	%1, [%3, %w0, uxtw #3]\n\t"
            :"=r"(opcode), "=r"(code), "+r"(PC), "+r"(ARMCode)
        );
        code(opcode);

        /* Increase instruction counter */
        reserved_reg_q20 = vaddq_u64(reserved_reg_q20, reserved_reg_q22);

        /*
            Per the 68k exception priority rules, within Group 1 Trace has
            priority over Interrupt (and over Illegal Instruction / Privilege
            Violation). So check trace first. If a trace exception is taken,
            PC now points at the trace vector's handler - do NOT also process
            a pending interrupt on this same boundary (that would stack an
            interrupt frame with the wrong return address); it stays pending
            and is picked up on the next loop iteration instead.
        */
        bool traceTaken = false;
        {
            uint32_t tbits = getSR() & (SR_T0 | SR_T1);
            if (tbits == SR_T1) {
                M68K_RaiseTraceException();
                traceTaken = true;
            } else if (tbits == SR_T0 && globals.trace_branch_flag) {
                M68K_RaiseTraceException();
                traceTaken = true;
            }
        }

        H6_POLL(ctx);
        /* Check if any interrupts are pending, modify PC and stack if necessary */
        if (!traceTaken && unlikely(ctx->INT64 != 0))
        {
            ProcessIRQ(ctx);
        }
    } while (likely(ARMCode != NULL) && (getSR() & (SR_T0 | SR_T1)) != 0);
}

void JITLoop()
{
    struct M68KState *ctx = getCTX();
    struct List *cache = ICache;
    struct LRU* lru = &LRU;

    while(1)
    {
#if !defined(PISTORM_ANY_MODEL) && !defined(EMU68_H6)
        if (unlikely(PC == 0)) {
            return;
        }
#endif
        /*
            Find unit in the LRU, if faild in the hashtable and if that faild
            in the "dumpster" along old code portions from previous "cache flush EPOCH"
            based on the PC value
        */
        ARMCode = (void*)FindUnitQuick(lru, cache, ctx);

        /* Unit does not exists? It was neither found nor recycled. Translate! */
        if (unlikely(ARMCode == NULL))
        {
            struct M68KTranslationUnit *unit;
            uint32_t copyPC = ctx->PC;

            /* Get the code. This never fails */
            unit = M68K_GetTranslationUnit((void*)(uintptr_t)copyPC);

#if EMU68_USE_LRU
            LRU_InsertBlock(lru, unit);
#endif
            /* Load CPU context - it was saved in FindUnitQuick */
            M68K_LoadContext(ctx);

            /* Prepare ARM pointer in x12 */
            ARMCode = unit->mt_ARMEntryPoint;
        }

        /* Call the code */
        ARMCode();
        h6_record_pc(PC);

        H6_POLL(ctx);
        /* Check if any interrupts are pending, modify PC and stack if necessary */
        if (unlikely(ctx->INT64 != 0))
        {
            ProcessIRQ(ctx);
            h6_record_irq(ctx->INTF.IPL,PC);
        }
        
        /* 
            If the JIT block cleared ARMCode (x12 register) e.g. as a result of
            writing to CACR, break the JIT loop and let the main loop decide which one
            to run again.
        */
        if (unlikely(ARMCode == 0)) return;
    }
}

void JITLoopWithCRC32()
{
    struct M68KState *ctx = getCTX();
    struct List *cache = ICache;

    while(1)
    {
#if !defined(PISTORM_ANY_MODEL) && !defined(EMU68_H6)
        if (unlikely(PC == 0)) {
            return;
        }
#endif
        /*
            Find unit without checking LRU
        */
        struct M68KTranslationUnit *node = FindUnitNoLRU(cache);

        /* Save context, functions called below can */
        M68K_SaveContext(ctx);

        /* If unit was found, verify CRC32 */
        if (likely(node != NULL)) {
            node = M68K_VerifyUnitCRC32(node);
        }

        /* If unit was not found or was destroyed by VerifyUnit, translate it now */
        if (unlikely(node == NULL)) {
            node = M68K_GetTranslationUnit((uint16_t *)(uintptr_t)ctx->PC);
        }

        ARMCode = node->mt_ARMEntryPoint;

        M68K_LoadContext(ctx);

        /* Call the code */
        ARMCode();
        h6_record_pc(PC);

        H6_POLL(ctx);
        /* Check if any interrupts are pending, modify PC and stack if necessary */
        if (unlikely(ctx->INT64 != 0))
        {
            ProcessIRQ(ctx);
            h6_record_irq(ctx->INTF.IPL,PC);
        }

        /* 
            If the JIT block cleared ARMCode (x12 register) e.g. as a result of
            writing to CACR, break the JIT loop and let the main loop decide which one
            to run again.
        */
        if (unlikely(ARMCode == 0)) return;
    }
}

void MainLoop()
{
    struct M68KState *ctx = getCTX();

    LRU_InvalidateAll();
    jit_default[0] = ctx->JIT_CONTROL;
    jit_default[1] = ctx->JIT_CONTROL2;
    jit_default[2] = ctx->JIT_SOFTFLUSH_THRESH;

    M68K_LoadContext(ctx);

    /* The JIT loop is running forever */
    while(1)
    {
#if !defined(PISTORM_ANY_MODEL) && !defined(EMU68_H6)
        if (unlikely(PC == 0)) {
            M68K_SaveContext(ctx);
            h6_record_exit();
            return;
        }
#endif
        /* Get SR register */
        uint32_t sr = vgetq_lane_u16(vreinterpretq_u16_u64(reserved_reg_q19), 5);

        /* If trace mode is enabled go to interpreter */
        if (unlikely((sr & (SR_T0 | SR_T1)) != 0))
        {
            TraceInterpreterLoop();
        }
        /* If caches are enabled, go into JIT loop */
        else if (likely(getCACR() & CACR_IE))
        {
            JITLoop();
        }
        /* Caches disabled and interpreter requested? */
        else if (ctx->JIT_CONTROL & JCCF_INTERPRETER)
        {
            InterpreterLoop();
        }
        /* Caches disabled but interpreter not requested, do it "the old way" */
        else
        {
            JITLoopWithCRC32();
        }
    }
}

void M68kReportInterrupt(int irq)
{
    struct M68KState * ctx = getCTX();
    
    /* TODO - add more types (we have 8 slots in total) here */
    if (irq == 1) ctx->INTF.ARM = 1;
    else if (irq == 2) ctx->INTF.ARM_err = 1;
}

#ifdef H6_TRACE
/* R49: HDMI/display register snapshot into ring bytes 0x2000.. (device byte order). */
void h6_hdmi_snapshot(void)
{
    static const struct { uintptr_t base; unsigned bytes, stride; } blk[]={
        {0x01000000UL,256u,4u},
        {0x01100000UL,256u,4u},
        {0x01100800UL,256u,4u},
        {0x01101800UL,256u,4u},
        {0x06510000UL,256u,4u},
        {0x06515000UL,512u,4u},
        {0x06010000UL,256u,4u},
        {0x06000000UL,32u,1u},
        {0x06001000UL,256u,1u},
        {0x06002000UL,64u,1u},
        {0x06003000UL,256u,1u},
        {0x06004000UL,64u,1u},
        {0x03001000UL,4096u,4u}
    };
    r47_init();
    uint8_t *dst=(uint8_t*)&h6_r47_ring[2048];
    *(uint32_t*)dst=0x48444d49u; dst+=16;
    for(unsigned b=0;b<sizeof(blk)/sizeof(blk[0]);b++){
        for(unsigned o=0;o<blk[b].bytes;o+=blk[b].stride){
            if(blk[b].stride==4){ uint32_t v=*(volatile uint32_t*)(blk[b].base+o); *(uint32_t*)(dst+o)=v; }
            else dst[o]=*(volatile uint8_t*)(blk[b].base+o);
        }
        dst+=blk[b].bytes;
    }
    for(unsigned i=2048;i<4096;i+=16)__asm__ volatile("dc cvac,%0"::"r"(&h6_r47_ring[i]):"memory");
    __asm__ volatile("dsb sy":::"memory");
}
#endif
