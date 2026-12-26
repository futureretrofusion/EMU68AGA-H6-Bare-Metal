/* SPDX-License-Identifier: GPL-2.0-only
 * StormAGA H6 R04: Original Pi5 AGA119/AGA122 portable chipset smoke-test.
 * This is a *diagnostic-only* initialization. It does not install 68k MMIO,
 * enable guest CPU execution, or initialize HDMI / SDMMC / USB.
 * Reuse the exact portable donor library; do not rewrite its chipset timing.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "tlsf.h"
#include "support.h"
#include "stormaga_pi5_bus.h"
#include "M68k.h"
#include "globals.h"
extern struct M68KState *__m68k_state;

#define H6_CHIP_BYTES 0x00200000u
#include "stormaga_cia.h"
#include "h6_rtg.h"
#include "h6_dt.h"
static frf_stormaga_cia_t storm_cia;
static frf_stormaga_pi5_bus_t h6_aga_bus;

int h6_stormaga_chipset_probe(void)
{
    kprintf("[H6 AGA] Allocating 2 MiB guest Chip RAM via Emu68 TLSF\n");
    uint8_t *chip=(uint8_t *)tlsf_malloc_aligned(tlsf,H6_CHIP_BYTES,4096u);
    if(!chip) {
        kprintf("[H6 AGA] FAIL: Emu68 bootstrap TLSF could not supply Chip RAM\n");
        return 0;
    }
    /* Reserve this allocation for subsequent guest CPU mapping.
     * Do not permit low guest 68k addresses to point at H6 MMIO. */
    memset(chip,0,H6_CHIP_BYTES);
    frf_stormaga_cia_reset(&storm_cia);
    int rc=frf_stormaga_pi5_init(&h6_aga_bus,chip,H6_CHIP_BYTES,0,1);
    if(rc) {
        kprintf("[H6 AGA] FAIL: original Pi5 StormAGA core init=%d\n",rc);
        tlsf_free(tlsf,chip);
        return 0;
    }
    {   /* three pages in one block: interlaced frames woven, others without tearing */
        const uint32_t n=AGA_OUT_W*AGA_OUT_H; uint32_t *f=(uint32_t*)tlsf_malloc_aligned(tlsf,3u*n*4u,4096u);
        if(f){ memset(f,0,3u*n*4u); aga_set_framebuffers3(h6_aga_bus.chipset.core,f,f+n,f+2u*n); }
        aga_set_weave(h6_aga_bus.chipset.core,1);
    }
    uint32_t r=0;
    if (!frf_stormaga_pi5_write(&h6_aga_bus,0x00001000u,4u,0x12345678u) ||
        !frf_stormaga_pi5_read(&h6_aga_bus,0x00001000u,4u,&r) ||
        r!=0x12345678u) {
        kprintf("[H6 AGA] FAIL: 68k big-endian Chip RAM bus parity r=%08x\n",r);
        return 0;
    }
    /* Original AGA chipset's DMACONR can be read through virtual custom
     * registers. Do not fake a successful read of an unsupported device. */
    if(!frf_stormaga_pi5_read(&h6_aga_bus,0x00dff002u,2u,&r)) {
        kprintf("[H6 AGA] FAIL: original AGA DMACONR not accessible\n");
        return 0;
    }
    kprintf("[H6 AGA] PARITY: Chip 2 MiB, wordbus 0x12345678, AGA DMACONR=%04x\n",
        (unsigned)(r & 65535u));
    kprintf("[H6 AGA] Core provenance: original Pi5 AGA119 bridge + AGA122 engine\n");
    kprintf("[H6 AGA] SAFE_STOP_CHIPSET: no JIT guest, Kickstart, HDMI or SDMMC yet.\n");
    return 1;
}

#include "h6_private_media.h"

/* This stage uses the SAME initialized AGA instance as the H6 chipset probe.
 * ADF is copied into original PiStormAGA virtual DF0. Not an Amiga boot yet. */
int h6_stormaga_media_mount(const void *data,unsigned bytes)
{
    struct h6_private_media_view media={0};
    int rc=h6_parse_private_media((const uint8_t*)data,bytes,&media);
    if(rc) {
        kprintf("[H6 MEDIA] FAIL: original private Pi5 bundle contract, code=%d\n",rc);
        return 0;
    }
    kprintf("[H6 MEDIA] Original 1MiB Kickstart validated, reset=F800D2\n");
    kprintf("[H6 MEDIA] Original SysInfo 901120-byte ADF validated.\n");
    if(!h6_aga_bus.chipset.core) return 0;
    if(!media.adf){ frf_stormaga_pi5_run_frame(&h6_aga_bus); return 1; } /* hard disk boot: DF0 empty */
    rc=pi5_aga119_insert_adf(&h6_aga_bus.chipset,0,media.adf,media.adf_size,1);
    if(rc) {
        kprintf("[H6 MEDIA] FAIL: virtual DF0 insertion rc=%d\n",rc);
        return 0;
    }
    kprintf("[H6 MEDIA] Original AGA virtual DF0 inserted, write-protected.\n");
    frf_stormaga_pi5_run_frame(&h6_aga_bus);
    kprintf("[H6 MEDIA] Original AGA frame counter=%d; PAL core active.\n",
            (unsigned)h6_aga_bus.chipset.frames);
    return h6_aga_bus.chipset.frames!=0u;
}

uint8_t *h6_chip(void){return h6_aga_bus.chip_ram;}

#include "config.h"
#include "mmu.h"
#include "cache.h"
#include "h6_ohci_hid.h"
#include "h6_screen.h"
#include "h6_hdd.h"
#include "h6_audio.h"
#include "h6_pad.h"
#define REG46(n) (*(volatile uint32_t*)(0x07000100UL+4*(n)))
static void progress46(uint32_t v){REG46(7)=__builtin_bswap32(0x46000000u|v);}
/* R54: the AGA core finishes blit DATA at once but leaves BBUSY set until the
 * host reports completion (cfg.blit_immediate=0). Nothing on H6 ever did, so
 * Kickstart WaitBlit() spun forever. 64 colour clocks is about 9 us. */
extern int aga_blit_pending(aga_t *);
extern void aga_blit_complete(aga_t *);
extern int aga_last_frame_had_data(const aga_t *);
static volatile uint64_t blit_t0;
unsigned h6_pic_seen;
static void blit_service(uint64_t t,uint64_t line_ticks)
{
    aga_t *core=h6_aga_bus.chipset.core;
    if(!aga_blit_pending(core)){ blit_t0=0; return; }
    if(!blit_t0){ blit_t0=t; return; }
    /* as long as the real blitter would take (227 colour clocks to the line), as on the Pi 3 */
    const uint64_t real=(uint64_t)aga_blit_duration(core)*line_ticks/227u;
    if(t-blit_t0>=(real>line_ticks/7u?real:line_ticks/7u)){ aga_blit_complete(core); blit_t0=0; }
}
extern void dsk_line_tick(aga_t *);
uint64_t h6_next_tick;                       /* cntpct value of the next scanline */
volatile int *h6_ipl_ptr=(volatile int*)&h6_aga_bus.chipset.ipl;
uint32_t h6_last_pc;
_Static_assert(sizeof(h6_aga_bus.chipset.ipl)==sizeof(int),"ipl is loaded directly by the CPU loop");
static uint64_t interval;
/* read by the CPU loop after every block: keep it away from anything CPU3 writes */
volatile int h6_dual __attribute__((aligned(64)));
static char h6_dual_pad[60] __attribute__((used,aligned(4)));
//                          /* 1: CPU3 runs the chipset */
/* Ticket lock: CPU0 register accesses and CPU3 scanlines take strict turns. */
static volatile uint32_t lk_next,lk_owner;
static inline void lock46(void)
{
    if(!h6_dual)return;
    const uint32_t me=__atomic_fetch_add(&lk_next,1u,__ATOMIC_ACQUIRE);
    while(__atomic_load_n(&lk_owner,__ATOMIC_ACQUIRE)!=me)__asm__ volatile("yield");
}
static inline void unlock46(void){ if(h6_dual)__atomic_store_n(&lk_owner,lk_owner+1u,__ATOMIC_RELEASE); }
static inline uint64_t now46(void){ uint64_t t; __asm__ volatile("mrs %0,cntpct_el0":"=r"(t)); return t; }
static void usb_input(int frame)             /* chipset side, inside the lock */
{
    if(frame){
        uint8_t rep[4];
        if(h6_usb_mouse(rep))frf_stormaga_pi5_usb_mouse(&h6_aga_bus,rep,4u);
    }
    const int k=h6_usb_key_peek();           /* CIA-A serial handshake paces the keys */
    if(k>=0 && frf_stormaga_cia_usb_key(&storm_cia,(uint8_t)k))h6_usb_key_drop();
}
static void usb_service(void)                /* every 2 ms on whichever core owns USB */
{
    static uint64_t due; const uint64_t t=now46();
    if(t>=due){ h6_usb_poll(); due=now46()+interval*31u; }
}
static unsigned h6_cores=1;
/* Zorro III Fast RAM, announced through AutoConfig at $E80000. Emu68 joins subroutine
 * calls into one block only for code above $F00000, so programs must not live in Chip. */
#define FAST_PA 0x50000000UL
#define FAST_SZ 0x08000000UL
static uint32_t h6_fast_mb; static uintptr_t z3_base; static int z3_state=2;   /* 0 = waiting for config, 2 = absent/done */
extern int h6_ram_span_contains(uint64_t start,uint64_t end);
static const uint8_t z3_id[64]={
    [0]=0xa,3,                       /* er_Type: Zorro III, add to free memory, size code 3 */
    [2]=0xf,0xe,                     /* er_Product 1 (this byte and all below read inverted) */
    [4]=0x4,0xf,                     /* er_Flags: MEMSPACE | EXTENDED sizes | ZORRO_III */
    [6]=0xf,0xf, [8]=0xf,0x8,0xf,0xd,/* er_Manufacturer 0x0702 */
    [12]=0xf,0xf,0xf,0xf,0xf,0xf,0xf,0xe,0xf,0xf,0xf,0xf,0xf,0xf,0xf,0xf,0xf,0xf,0xf,0xf };
void *h6_guest_ptr(uint32_t a,uint32_t len)
{
    if(a<H6_CHIP_BYTES && len<=H6_CHIP_BYTES-a)return h6_chip()+a;
    if(z3_base && a>=z3_base && a-z3_base<FAST_SZ && len<=FAST_SZ-(a-z3_base))return (void*)(0xffffff9000000000ULL+FAST_PA+(a-z3_base));
    return 0;
}
static void z3_reset(void){ if(h6_fast_mb)z3_state=0; }
void h6_fast_init(void)
{
    const uintptr_t j=(uintptr_t)globals.m68k_jit_phys_base;
    if(!h6_ram_span_contains(FAST_PA,FAST_PA+FAST_SZ) || (j<FAST_PA+FAST_SZ && j+0x04000000UL>FAST_PA))return;
    h6_fast_mb=FAST_SZ>>20; z3_state=0;
}
static int z3_io(unsigned a,int n,uint64_t *v,int wr)
{
    const unsigned r=a-0xe80000u;
    if(!wr){
        if(z3_state){ *v=n==1?255u:n==2?65535u:0xffffffffu; return 1; }
        uint32_t x=0;
        for(int i=0;i<n;i++){ const unsigned o=r+(unsigned)i; x=x<<8|((o&1u)||o>=128u?0xffu:(o>=64u?(o==64u||o==66u?0x0fu:0xffu):(uint32_t)z3_id[o/2u]<<4|0xfu)); }
        *v=x; return 1;
    }
    if(z3_state)return 1;
    if(r==0x44u && n>=2){
        const uintptr_t base=(uintptr_t)((n==4?*v>>16:*v)&0xffffu)<<16;
        if(base>=0x10000000UL && base+FAST_SZ<=0x80000000UL)
            { mmu_map(FAST_PA,base,FAST_SZ,MMU_ACCESS|MMU_ISHARE|MMU_ALLOW_EL0|MMU_ATTR_CACHED,0); z3_base=base; }
        else h6_fast_mb=0;
        z3_state=2;
    }else if(r==0x4cu||r==0x4eu)z3_state=2;
    return 1;
}
/* A finished picture goes to the video core. Its buffer is not drawn into again until
 * vid_done catches up with vid_req. */
static const uint32_t *vid_px; static uint32_t vid_req,vid_done;
static int vid_woven;
static void frame_end(frf_stormaga_pi5_bus_t *b)      /* chipset core, inside the lock */
{
    if(!h6_pic_seen && aga_last_frame_had_data(b->chipset.core))h6_pic_seen=1;
    if(__atomic_load_n(&vid_done,__ATOMIC_ACQUIRE)==vid_req){
        vid_woven=aga_frame_woven(b->chipset.core,0);
        vid_px=pi5_aga119_framebuffer(&b->chipset);
        __atomic_store_n(&vid_req,vid_req+1u,__ATOMIC_RELEASE);
    }
    /* behind real time: the core leaves out the pixels of a few frames, never the timing */
    aga_set_frame_skip(b->chipset.core,h6_rtg_active()||now46()>h6_next_tick+interval*60u);
}
static volatile int rebooting;
static void video_service(void)                       /* video core */
{
    const int rtg=h6_rtg_service(now46(),interval*15625u);
    if(__atomic_load_n(&vid_req,__ATOMIC_ACQUIRE)==vid_done)return;
    static uint64_t t0,ts; static uint32_t fs;
    const uint64_t t=now46(); const uint32_t f=h6_aga_bus.chipset.frames;
    if(!t0){ t0=ts=t; fs=f; }
    if(f>75 && !rtg)h6_screen_update(vid_px,vid_woven);
    __atomic_store_n(&vid_done,vid_done+1u,__ATOMIC_RELEASE);
    if(t-ts>=interval*15625u){
        h6_screen_status((uint32_t)(((uint64_t)(f-fs)*interval*156250u)/(t-ts)),
            h6_fast_mb,(int)h6_cores,h6_last_pc);
        ts=t; fs=f;
        REG46(6)=__builtin_bswap32(h6_last_pc);
    }
    REG46(4)=__builtin_bswap32(f);
    /* once a picture has been displayed the watchdog is reloaded for as long as
     * frames run; only a blank machine is reset after 120 s. An RTG screen is a picture
     * too: it never fetches native bitplanes, so h6_pic_seen must be set for it here. */
    if(rtg)h6_pic_seen=1;
    if(!rebooting && (h6_pic_seen || t-t0<interval*15625u*120u))
        *(volatile uint32_t*)0x07020410UL=__builtin_bswap32(0x14afu);
}
/* CPU0 takes the request at its next interrupt check, between two blocks of 68k code */
void h6_amiga_reboot(void){ struct M68KState *c=__m68k_state; if(c){ c->INTF.RESET=1; __asm__ volatile("dsb ish; sev"); } }
/* Whole-chip reset. The firmware does it with the watchdog the video core keeps reloading, so that
 * has to stop first. No crash marker: U-Boot must not take this for one. */
void h6_arm_reboot(void)
{
    extern int64_t h6_psci(uint64_t,uint64_t,uint64_t,uint64_t);
    rebooting=1; REG46(3)=0; __asm__ volatile("dsb sy");
    for(const uint64_t e=now46()+interval*3125u;now46()<e;){}       /* 0.2 s: a frame being drawn ends */
    h6_psci(0x84000009u,0,0,0);
    *(volatile uint32_t*)0x07020414UL=__builtin_bswap32(1u);        /* firmware came back: do it here */
    *(volatile uint32_t*)0x07020418UL=__builtin_bswap32(1u);
    *(volatile uint32_t*)0x07020410UL=__builtin_bswap32(0x14afu);
    for(;;)__asm__ volatile("wfe");
}
static void clock_init(uint64_t t)
{
    if(interval)return;
    __asm__ volatile("mrs %0,cntfrq_el0":"=r"(interval));
    interval/=15625;
    h6_next_tick=t;
}
/* R73: 8 colour clocks (2.3 us) of chipset at a time, as AGA-STORM does on the Pi 3; a whole line in one go put
 * every register the 68k changed within a line in the wrong place. Returns 1 at the end of a line. */
#define H6_CHUNK 8u
static volatile uint64_t h6_beam_tick; static uint64_t chunk_at;
static int line46(uint64_t t)
{
    static uint32_t cck,frac;
    frac+=(uint32_t)interval*H6_CHUNK; h6_next_tick+=frac/227u; frac%=227u;
    if(t>h6_next_tick+interval*313u)h6_next_tick=t; /* never owe more than one frame */
    frf_stormaga_pi5_bus_t *b=&h6_aga_bus;
    const uint32_t prev=b->chipset.frames; static uint32_t prev_frames;
    chunk_at=t;
    aga_run_cycles(b->chipset.core,(int)H6_CHUNK);
    b->chipset.elapsed_cck+=H6_CHUNK;
    __asm__ volatile("dmb ish":::"memory");
    h6_beam_tick=now46();
    blit_service(h6_beam_tick,interval);
    prev_frames+=b->chipset.frames-prev;
    cck+=H6_CHUNK;
    if(cck<227u)return 0;                       /* the rest once per line */
    cck-=227u;
    /* virtual DF0 turns 4x faster than a real drive; idle when the motor is off */
    for(unsigned k=0;k<3u;k++)dsk_line_tick(b->chipset.core);
    /* VHPOSR horizontal position is derived from this timestamp. */
    pi5_aga119_beam_publish_v24(&b->chipset,t,(uint32_t)(interval*15625u));
    h6_audio_line(b->chipset.core);
    frf_stormaga_cia_line(&storm_cia);
    const uint8_t cia_irq=frf_stormaga_cia_poll_irqs(&storm_cia);
    /* CIA /IRQ remains asserted while an unmasked ICR source is pending.
     * Reassert Paula PORTS/EXTER if the guest cleared INTREQ before reading ICR. */
    const uint8_t ca=storm_cia.timer[0].icr_pending&storm_cia.timer[0].icr_mask;
    const uint8_t cb=storm_cia.timer[1].icr_pending&storm_cia.timer[1].icr_mask;
    if(cia_irq||ca||cb){
        const uint16_t req=pi5_aga119_custom_read(&b->chipset,0x00dff01eu,2);
        if((cia_irq&1u)||(ca&&!(req&8u)))
            pi5_aga119_custom_write(&b->chipset,0x00dff09cu,2,0x8008u);
        if((cia_irq&2u)||(cb&&!(req&0x2000u)))
            pi5_aga119_custom_write(&b->chipset,0x00dff09cu,2,0xa000u);
    }
    const int frame=prev_frames!=0u; prev_frames=0;
    usb_input(frame);
    if(frame)frame_end(b);
    return 1;
}
/* single-core fallback: chipset time is stolen from the 68k */
static void tick46(void)
{
    const uint64_t t=now46();
    clock_init(t);
    blit_service(t,interval);
    if(h6_dual || t<h6_next_tick)return;
    while(!line46(t)){}                         /* one core for everything: whole lines as before */
    usb_service(); h6_hdd_service();
    video_service();
}
static volatile uint32_t core_alive[4],core_go;
static inline void core_ready(unsigned n)
{
    core_alive[n]=1; __asm__ volatile("dsb sy");
    while(!core_go)__asm__ volatile("yield");
}
static void cpu1_usb(void)
{
    core_ready(1); h6_usb_start();
    for(;;){ usb_service(); if(h6_hdd_busy())h6_hdd_service(); else __asm__ volatile("wfe"); }       /* CPU3 signals every scanline */
}
static void cpu2_video(void)
{
    core_ready(2);
    for(;;){ video_service(); __asm__ volatile("wfe"); }
}
extern uint32_t jit_default[3];
extern volatile int h6_paced;
/* EmuControl BW or SC, or any ICNT but the one Emu68 starts with; the wrapper undoes all of them at the end */
static int pace_wanted(const struct M68KState *c)
{
    return (c->JIT_CONTROL2&(JC2F_BLITWAIT|JC2F_CHIP_SLOWDOWN)) ||
        ((c->JIT_CONTROL^jit_default[0])>>JCCB_INSN_DEPTH&JCCB_INSN_DEPTH_MASK);
}
static void cpu3_chipset(void)
{
    core_ready(3);
    const int do_usb=!core_alive[1],do_video=!core_alive[2]; /* adopt the job of a missing core */
    if(do_usb)h6_usb_start();
    for(;;){
        const uint64_t t=now46();
        if(t<h6_next_tick){
            if(aga_blit_pending(h6_aga_bus.chipset.core)){ lock46(); blit_service(now46(),interval); unlock46(); }
            else __asm__ volatile("yield");
        }else if(t-chunk_at<interval*H6_CHUNK/454u)__asm__ volatile("yield");   /* late: at most twice real time */
        else{
            lock46(); const int line=line46(t); unlock46();
            if(line){
            { extern volatile uint32_t h6_slow_ticks; struct M68KState *k=__m68k_state; if(k && ((h6_slow_ticks && !h6_paced) || pace_wanted(k)!=h6_paced))k->INTF.SLOW=1; }
            __asm__ volatile("dsb ish; sev");
            if(do_usb){ usb_service(); h6_hdd_service(); }
            if(do_video)video_service();
            }
        }
        /* translated 68k loops leave only when INT64 is non-zero */
        struct M68KState *c=__m68k_state;
        if(c){ const uint8_t l=(uint8_t)frf_stormaga_pi5_ipl(&h6_aga_bus); if(c->INTF.IPL!=l){ lock46(); c->INTF.IPL=(uint8_t)frf_stormaga_pi5_ipl(&h6_aga_bus); unlock46(); __asm__ volatile("dsb ish; sev"); } }   /* wakes STOP */
    }
}
extern int h6_core_launch(unsigned,void (*)(void),volatile uint32_t *);
void h6_start_cores(void)
{
    h6_audio_init();
    clock_init(now46());
    if(h6_core_launch(3,cpu3_chipset,&core_alive[3])){ h6_usb_start(); return; } /* one core does it all */
    h6_cores=2;
    if(!h6_core_launch(2,cpu2_video,&core_alive[2]))h6_cores++;
    if(!h6_core_launch(1,cpu1_usb,&core_alive[1]))h6_cores++;
    h6_dual=1; h6_next_tick=now46(); __asm__ volatile("dsb sy"); core_go=1; __asm__ volatile("dsb sy");
}
static unsigned ovl=1;
/* Chip RAM as the 68k sees it: mapped (fast) normally, trapped and paced while the wrapper's settings are
 * active. The chipset, disk and sound cores have their own view and are not affected. */
volatile int h6_paced;
extern void mmu_unmap(uintptr_t,uintptr_t);
static void chip_view(void)
{
    enum { FL=MMU_ACCESS|MMU_ISHARE|MMU_ALLOW_EL0|MMU_ATTR_CACHED };
    if(h6_paced && !ovl){ mmu_unmap(0,H6_CHIP_BYTES); return; }
    mmu_map(mmu_virt2phys((uintptr_t)h6_chip()),0,H6_CHIP_BYTES,FL,0);
    if(ovl)mmu_map(mmu_virt2phys(0xf80000UL),0,0x80000,FL|MMU_READ_ONLY,0);
}
/* where the code fetch finds chip RAM (or the ROM overlay) now, whether or not the 68k's view is mapped */
const uint8_t *h6_code_ptr(uint32_t a){ return h6_paced && !ovl?(const uint8_t*)h6_chip()+a:(const uint8_t*)(uintptr_t)a; }
/* Runs on CPU0 between 68k blocks */
void h6_pace_inner(void)
{
    const int w=pace_wanted(__m68k_state);
    if(w!=h6_paced){ lock46(); h6_paced=w; chip_view(); unlock46(); }
}
static unsigned h6_resets;
/* R48: 68k RESET instruction = /RST to the board: CIAs reset (OVL=1 -> ROM at $0),
 * Paula interrupts and Agnus DMA disabled. Chip RAM contents are preserved. */
static void guest_reset_locked(void);
void h6_guest_reset(void){ lock46(); guest_reset_locked(); unlock46(); }
static void guest_reset_locked(void)
{
    extern void h6_record_io(uint32_t,uint32_t,uint32_t);
    frf_stormaga_cia_reset(&storm_cia);
    if(!ovl){
        ovl=1; chip_view();
    }
    pi5_aga119_custom_write(&h6_aga_bus.chipset,0x00dff09au,2,0x7fffu);
    pi5_aga119_custom_write(&h6_aga_bus.chipset,0x00dff09cu,2,0x7fffu);
    pi5_aga119_custom_write(&h6_aga_bus.chipset,0x00dff096u,2,0x7fffu);
    h6_resets++; z3_reset(); h6_rtg_reset();
    h6_record_io(0xee0000u,0,h6_resets);
}
__asm__(".text\n.align 4\n.global h6_reset_asm\nh6_reset_asm:\n"
        "stp x29,x30,[sp,#-16]!\nsub sp,sp,#512\n"
        "stp q0,q1,[sp,#0]\nstp q2,q3,[sp,#32]\nstp q4,q5,[sp,#64]\nstp q6,q7,[sp,#96]\n"
        "stp q8,q9,[sp,#128]\nstp q10,q11,[sp,#160]\nstp q12,q13,[sp,#192]\nstp q14,q15,[sp,#224]\n"
        "stp q16,q17,[sp,#256]\nstp q18,q19,[sp,#288]\nstp q20,q21,[sp,#320]\nstp q22,q23,[sp,#352]\n"
        "stp q24,q25,[sp,#384]\nstp q26,q27,[sp,#416]\nstp q28,q29,[sp,#448]\nstp q30,q31,[sp,#480]\n"
        "bl h6_guest_reset\n"
        "ldp q0,q1,[sp,#0]\nldp q2,q3,[sp,#32]\nldp q4,q5,[sp,#64]\nldp q6,q7,[sp,#96]\n"
        "ldp q8,q9,[sp,#128]\nldp q10,q11,[sp,#160]\nldp q12,q13,[sp,#192]\nldp q14,q15,[sp,#224]\n"
        "ldp q16,q17,[sp,#256]\nldp q18,q19,[sp,#288]\nldp q20,q21,[sp,#320]\nldp q22,q23,[sp,#352]\n"
        "ldp q24,q25,[sp,#384]\nldp q26,q27,[sp,#416]\nldp q28,q29,[sp,#448]\nldp q30,q31,[sp,#480]\n"
        "add sp,sp,#512\nldp x29,x30,[sp],#16\nret\n");
static int io_locked(unsigned a,int n,uint64_t *v,int wr)
{
    static unsigned seen;
    if(n==8){
        uint64_t hi=wr?*v>>32:0,lo=wr?(uint32_t)*v:0;
        if(!io_locked(a,4,&hi,wr)||!io_locked(a+4,4,&lo,wr))return 0;
        if(!wr)*v=(hi<<32)|(uint32_t)lo;
        return 1;
    }
    if(n!=1 && n!=2 && n!=4)return 0;
    if(!seen){ progress46(23); seen=1; }
#ifdef H6_TRACE
    { extern void h6_record_io(uint32_t,uint32_t,uint32_t);
      h6_record_io(a,(wr?0x80000000u:0u)|((uint32_t)n<<24),wr?(uint32_t)*v:0xffffffffu); }
#endif
    tick46();
    if(a>=0xbf0000 && a<0xc00000){
        uint32_t val=0;
        uint8_t bits=0;
        if(!wr && a==0xbfe001){
            pi5_aga119_ciaa_pra_disk(&h6_aga_bus.chipset,&bits);
            storm_cia.ports.inputs_a=(storm_cia.ports.inputs_a&0x03)|(bits&0x3c)|
                (h6_aga_bus.chipset.mouse.left||(h6_pad_port[0]&0x10000u)?0u:0x40u)|(h6_pad_port[1]&0x10000u?0u:0x80u);
        }
        if(!wr && frf_stormaga_cia_read(&storm_cia,a,n,&val)){*v=val;return 1;}
        if(wr && frf_stormaga_cia_write(&storm_cia,a,n,(uint32_t)*v)){
            unsigned next=storm_cia.ports.rom_overlay;
            if(next!=ovl){
                ovl=next; chip_view();
                progress46(24);
            }
            if(a==0xbfd100 && n==1)pi5_aga119_ciab_prb(&h6_aga_bus.chipset,*v);
            return 1;
        }
    }
    if(a>=0xe80000 && a<0xe90000)return z3_io(a,n,v,wr);
    if(wr && a==0xdff024 && (*v&0x8000))progress46(25);
    if(wr && a>=0xe00000 && a<0x1000000)return 1;
    if(wr && a<0x80000 && ovl)return 1;
    uint32_t x=0;
    if(wr && a<=0xdff05e && a+(unsigned)n>0xdff058)blit_t0=0; /* new blit restarts the delay */
    int ok=wr?frf_stormaga_pi5_write(&h6_aga_bus,a,n,*v):frf_stormaga_pi5_read(&h6_aga_bus,a,n,&x);
    /* R76: a CIA holds its /IRQ until its ICR is read, so Paula latches PORTS/EXTER again the moment a program
     * clears them first. The once-a-line check in the chipset loop came up to 64 us late: a fast CPU had read the
     * ICR by then and the second interrupt was lost. Jesus on E's (LSD) counts on it, its music and every effect
     * ran at half speed. */
    if(wr && a<=0xdff09du && a+(unsigned)n>0xdff09cu){
        for(unsigned c=0;c<2u;c++)
            if(__atomic_load_n(&storm_cia.timer[c].icr_pending,__ATOMIC_ACQUIRE)&storm_cia.timer[c].icr_mask&0x1fu)
                pi5_aga119_custom_write(&h6_aga_bus.chipset,0x00dff09cu,2,c?0xa000u:0x8008u);
    }
    if(!wr)*v=ok?x:(n==1?255u:n==2?65535u:0xffffffffu);
    return 1;
}

int h6_io_inner(unsigned a,int n,uint64_t *v,int wr)
{
    /* Pure status reads need no turn: VPOSR VHPOSR INTENAR INTREQR. */
    if(a>=H6_MBOX && a<H6_MBOX+0x100u && h6_mbox_mmio(a,n,v,wr))return 1;
    if(a>=0xef0000 && a<0xf00000 && h6_hdd_mmio(a,n,v,wr))return 1;   /* disk: no chipset lock */
    /* R73: the beam at any size, never more than one step ahead of what the chipset has done */
    if(h6_dual && !wr && a>=0xdff000u && a<0xe00000u && aga_is_beam_reg(a) && (n==1||n==2||(n==4&&(a&0x1feu)==4u))){
        aga_t *const core=h6_aga_bus.chipset.core;
        const uint64_t bt=h6_beam_tick; const uint32_t bw=aga_beam_word(core); const uint64_t t=now46();
        uint64_t add=t>bt?(t-bt)*227u/interval:0u; if(add>H6_CHUNK)add=H6_CHUNK;
        *v=aga_beam_value(core,bw,a,n,(uint32_t)add,1); return 1;
    }
    if(h6_dual && !wr && n==2 && (a==0xdff01cu||a==0xdff01eu)){
        uint32_t x=0; if(frf_stormaga_pi5_read(&h6_aga_bus,a,2,&x)){ *v=x; return 1; }
    }
    /* EmuControl BW: hold a write to the blitter registers until the running blit is over. Outside the
     * lock, because the chipset core needs it to finish the blit; never longer than one frame. */
    if(h6_dual && wr && a<0xdff076u && a+(unsigned)n>0xdff040u && __m68k_state && (__m68k_state->JIT_CONTROL2&JC2F_BLITWAIT)){
        const uint64_t e=now46()+interval*313u;
        uint32_t x=0;                      /* BBUSY, DMAEN and BLTEN together, as Emu68 tests on the PiStorm */
        while(frf_stormaga_pi5_read(&h6_aga_bus,0xdff002u,2,&x) && (x&0x4240u)==0x4240u && now46()<e)__asm__ volatile("yield");
    }
    lock46(); const int r=io_locked(a,n,v,wr);
    /* INTENA/INTREQ/CIA writes take effect before the next 68k instruction block */
    if(h6_dual && wr){ struct M68KState *c=__m68k_state; const uint8_t l=(uint8_t)frf_stormaga_pi5_ipl(&h6_aga_bus); if(c && c->INTF.IPL!=l)c->INTF.IPL=l; }
    unlock46();
    return r;
}

int h6_ipl_inner(void){
    if(!h6_dual)tick46();
    return frf_stormaga_pi5_ipl(&h6_aga_bus);
}

__asm__(".text\n.align 4\n.global h6_io\nh6_io:\nstp x12,x30,[sp,#-16]!\nstp x18,x17,[sp,#-16]!\nstp x13,x14,[sp,#-16]!\nstp x15,x16,[sp,#-16]!\nstp q0,q1,[sp,#-32]!\nstp q2,q3,[sp,#-32]!\nstp q4,q5,[sp,#-32]!\nstp q6,q7,[sp,#-32]!\nstp q8,q9,[sp,#-32]!\nstp q10,q11,[sp,#-32]!\nstp q12,q13,[sp,#-32]!\nstp q14,q15,[sp,#-32]!\nstp q16,q17,[sp,#-32]!\nstp q18,q19,[sp,#-32]!\nstp q20,q21,[sp,#-32]!\nstp q22,q23,[sp,#-32]!\nstp q24,q25,[sp,#-32]!\nstp q26,q27,[sp,#-32]!\nstp q28,q29,[sp,#-32]!\nstp q30,q31,[sp,#-32]!\nbl h6_io_inner\nldp q30,q31,[sp],#32\nldp q28,q29,[sp],#32\nldp q26,q27,[sp],#32\nldp q24,q25,[sp],#32\nldp q22,q23,[sp],#32\nldp q20,q21,[sp],#32\nldp q18,q19,[sp],#32\nldp q16,q17,[sp],#32\nldp q14,q15,[sp],#32\nldp q12,q13,[sp],#32\nldp q10,q11,[sp],#32\nldp q8,q9,[sp],#32\nldp q6,q7,[sp],#32\nldp q4,q5,[sp],#32\nldp q2,q3,[sp],#32\nldp q0,q1,[sp],#32\nldp x15,x16,[sp],#16\nldp x13,x14,[sp],#16\nldp x18,x17,[sp],#16\nldp x12,x30,[sp],#16\nret\n");

__asm__(".text\n.align 4\n.global h6_ipl\nh6_ipl:\nstp x12,x30,[sp,#-16]!\nstp x18,x17,[sp,#-16]!\nstp x13,x14,[sp,#-16]!\nstp x15,x16,[sp,#-16]!\nstp q0,q1,[sp,#-32]!\nstp q2,q3,[sp,#-32]!\nstp q4,q5,[sp,#-32]!\nstp q6,q7,[sp,#-32]!\nstp q8,q9,[sp,#-32]!\nstp q10,q11,[sp,#-32]!\nstp q12,q13,[sp,#-32]!\nstp q14,q15,[sp,#-32]!\nstp q16,q17,[sp,#-32]!\nstp q18,q19,[sp,#-32]!\nstp q20,q21,[sp,#-32]!\nstp q22,q23,[sp,#-32]!\nstp q24,q25,[sp,#-32]!\nstp q26,q27,[sp,#-32]!\nstp q28,q29,[sp,#-32]!\nstp q30,q31,[sp,#-32]!\nbl h6_ipl_inner\nldp q30,q31,[sp],#32\nldp q28,q29,[sp],#32\nldp q26,q27,[sp],#32\nldp q24,q25,[sp],#32\nldp q22,q23,[sp],#32\nldp q20,q21,[sp],#32\nldp q18,q19,[sp],#32\nldp q16,q17,[sp],#32\nldp q14,q15,[sp],#32\nldp q12,q13,[sp],#32\nldp q10,q11,[sp],#32\nldp q8,q9,[sp],#32\nldp q6,q7,[sp],#32\nldp q4,q5,[sp],#32\nldp q2,q3,[sp],#32\nldp q0,q1,[sp],#32\nldp x15,x16,[sp],#16\nldp x13,x14,[sp],#16\nldp x18,x17,[sp],#16\nldp x12,x30,[sp],#16\nret\n");
__asm__(".text\n.align 4\n.global h6_pace_switch\nh6_pace_switch:\nstp x12,x30,[sp,#-16]!\nstp x18,x17,[sp,#-16]!\nstp x13,x14,[sp,#-16]!\nstp x15,x16,[sp,#-16]!\nstp q0,q1,[sp,#-32]!\nstp q2,q3,[sp,#-32]!\nstp q4,q5,[sp,#-32]!\nstp q6,q7,[sp,#-32]!\nstp q8,q9,[sp,#-32]!\nstp q10,q11,[sp,#-32]!\nstp q12,q13,[sp,#-32]!\nstp q14,q15,[sp,#-32]!\nstp q16,q17,[sp,#-32]!\nstp q18,q19,[sp,#-32]!\nstp q20,q21,[sp,#-32]!\nstp q22,q23,[sp,#-32]!\nstp q24,q25,[sp,#-32]!\nstp q26,q27,[sp,#-32]!\nstp q28,q29,[sp,#-32]!\nstp q30,q31,[sp,#-32]!\nbl h6_pace_inner\nldp q30,q31,[sp],#32\nldp q28,q29,[sp],#32\nldp q26,q27,[sp],#32\nldp q24,q25,[sp],#32\nldp q22,q23,[sp],#32\nldp q20,q21,[sp],#32\nldp q18,q19,[sp],#32\nldp q16,q17,[sp],#32\nldp q14,q15,[sp],#32\nldp q12,q13,[sp],#32\nldp q10,q11,[sp],#32\nldp q8,q9,[sp],#32\nldp q6,q7,[sp],#32\nldp q4,q5,[sp],#32\nldp q2,q3,[sp],#32\nldp q0,q1,[sp],#32\nldp x15,x16,[sp],#16\nldp x13,x14,[sp],#16\nldp x18,x17,[sp],#16\nldp x12,x30,[sp],#16\nret\n");
