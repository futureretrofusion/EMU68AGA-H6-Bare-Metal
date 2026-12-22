/* SPDX-License-Identifier: GPL-2.0-or-later
 * Paula -> HDMI. The chipset core mixes 48 kHz stereo into a RAM ring; one DMA channel
 * plays that ring for ever into I2S1, which is wired to the HDMI controller inside the H6.
 * Register sequence: Linux sun4i-i2s / sun6i-dma / ccu-sun50i-h6 / dw-hdmi-i2s-audio and the
 * LibreELEC sunxi-hdmi machine driver (I2S, inverted frame clock, 2 slots of 32 bits, 128 fs).
 * PLL_AUDIO and the scanline clock share the 24 MHz crystal, so they cannot drift far. */
#include <stdint.h>
#include "support.h"
#include "config.h"
#include "tlsf.h"
#include "mmu.h"
#include "h6_audio.h"
#define CCU 0x03001000UL
#define I2S 0x05091000UL
#define DMA 0x03002000UL
#define CH  (DMA+0x100u)             /* DMA channel 0 */
#define HC  0x06000000UL
#define FRAMES 4096u                 /* 85 ms ring */
#define TARGET 1200u                 /* 25 ms ahead of the DMA */
int h6_audio_state; uint32_t h6_audio_resyncs;
static uint32_t *ring,wr,ring_pa; static int32_t slack;
static inline void set(uintptr_t a,uint32_t clr,uint32_t bits){ wr32le(a,(rd32le(a)&~clr)|bits); }
static inline void h8(unsigned r,uint8_t v){ *(volatile uint8_t*)(HC+r)=v; __asm__ volatile("dsb sy"); }
static inline uint8_t r8(unsigned r){ return *(volatile uint8_t*)(HC+r); }
static uint64_t now(void){ uint64_t t; __asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(t)); return t; }
static uint64_t freq(void){ uint64_t f; __asm__ volatile("mrs %0,cntfrq_el0":"=r"(f)); return f; }
static inline void us(uint32_t n){ const uint64_t e=now()+freq()/1000000u*n; while(now()<e){} }

#ifdef H6_TEST_VIRTIO                 /* emulator: no DMA, a clock stands in for its position */
uint32_t *h6_test_pcm,h6_test_pcm_n;
static uint64_t t0;
static uint32_t dma_pos(void){ return (uint32_t)((now()-t0)*48000u/freq())%FRAMES; }
#else
static uint32_t dma_pos(void)
{
    const uint32_t s=rd32le(CH+0x10u);
    return s>=ring_pa && s<=ring_pa+FRAMES*4u?((s-ring_pa)/4u)%FRAMES:0xffffffffu;
}
#endif
void h6_audio_init(void)
{
    ring=(uint32_t*)tlsf_malloc_aligned(tlsf,FRAMES*4u,4096u);
    uint32_t *lli=(uint32_t*)tlsf_malloc_aligned(tlsf,64u,64u);
    if(!ring||!lli){ h6_audio_state=-1; return; }
    const uint64_t pa=mmu_virt2phys((uintptr_t)ring),lp=mmu_virt2phys((uintptr_t)lli);
    if((pa+FRAMES*4u)>>32 || lp>>32){ h6_audio_state=-2; return; }
    ring_pa=(uint32_t)pa;
    for(unsigned i=0;i<FRAMES;i++)ring[i]=0;
    arm_flush_cache((uintptr_t)ring,FRAMES*4u);
#ifdef H6_TEST_VIRTIO
    h6_test_pcm=(uint32_t*)tlsf_malloc_aligned(tlsf,8u<<20,4096u); t0=now();
#else
    /* PLL_AUDIO: 24 MHz x 24.576 (sigma-delta) / 12 / 2 = 24.576 MHz */
    wr32le(CCU+0x178u,0xc00126e9u);
    wr32le(CCU+0x078u,(1u<<31)|(1u<<29)|(1u<<24)|(11u<<16)|(23u<<8)|1u);
    { const uint64_t e=now()+freq()/50u; while(!(rd32le(CCU+0x078u)&(1u<<28)))if(now()>e){ h6_audio_state=-3; return; } }
    us(100);
    wr32le(CCU+0xa14u,1u<<31);                         /* I2S1 module clock = PLL_AUDIO */
    set(CCU+0xa1cu,0,1u<<17); set(CCU+0xa1cu,0,1u<<1); /* I2S1 reset off, bus clock */
    set(CCU+0x70cu,0,1u<<16); set(CCU+0x70cu,0,1u);    /* DMA reset off, bus clock */
    set(CCU+0x804u,0,1u);                              /* DMA memory clock */
    us(10);
    wr32le(DMA+0x28u,4u);                              /* no clock autogating */
    /* I2S1: 48 kHz, 2 x 32 bit slots, 16 bit samples */
    wr32le(I2S+0x00u,1u);
    set(I2S+0x00u,(3u<<4)|(15u<<8),(1u<<18)|(1u<<17)|(1u<<8)|(1u<<4));   /* clocks out, line 0, I2S */
    set(I2S+0x04u,(1u<<19)|(0x3ffu<<8)|(1u<<7)|0x77u,(1u<<19)|(31u<<8)|(3u<<4)|7u);
    set(I2S+0x08u,3u<<4,0);                            /* zero padding below the sample */
    set(I2S+0x14u,0,1u<<2);
    wr32le(I2S+0x24u,(1u<<8)|(5u<<4)|3u);              /* MCLK 6.144 MHz, BCLK 3.072 MHz */
    set(I2S+0x30u,0xffu,0x11u);
    wr32le(I2S+0x44u,0); wr32le(I2S+0x48u,0x10u);
    set(I2S+0x34u,(3u<<20)|(15u<<16)|0xffffu,(1u<<20)|(1u<<16)|3u);
    /* HDMI: 48 kHz stereo PCM, automatic CTS */
    h8(0x3100,0x80); h8(0x4002,(uint8_t)~0x08u);
    h8(0x3205,0); h8(0x3204,0); h8(0x3203,0); h8(0x3202,0); h8(0x3201,6144u>>8); h8(0x3200,6144u&255u);
    h8(0x106e,0x02); h8(0x106f,0xd2);                  /* channel status: 48 kHz, 16 bit */
    h8(0x1063,(uint8_t)(r8(0x1063)&~1u));              /* two channel layout */
    h8(0x1025,(uint8_t)((r8(0x1025)&~0x70u)|0x10u)); h8(0x1027,0);
    h8(0x3206,4); h8(0x3100,0x21); h8(0x3101,0x10); h8(0x3103,0x04);
    h8(0x4001,(uint8_t)(r8(0x4001)&~0x08u));           /* audio clock on */
    /* one descriptor linked to itself: the ring repeats without any help */
    const uint32_t d[6]={(1u<<25)|(1u<<24)|(2u<<22)|(4u<<16)|(1u<<9)|(2u<<6)|1u,ring_pa,(uint32_t)I2S+0x20u,FRAMES*4u,8u,(uint32_t)lp};
    for(unsigned i=0;i<6u;i++)lli[i]=__builtin_bswap32(d[i]);
    arm_flush_cache((uintptr_t)lli,64u);
    set(I2S+0x14u,0,1u<<25); wr32le(I2S+0x28u,0);
    set(I2S+0x00u,0,1u<<2);
    wr32le(CH+0x00u,0); wr32le(CH+0x08u,(uint32_t)lp); wr32le(CH+0x04u,0); wr32le(CH+0x00u,1u);
    set(I2S+0x1cu,0,1u<<7);
    us(3000);
    const uint32_t a=dma_pos(); us(5000); const uint32_t b=dma_pos();
    if(a==0xffffffffu||b==0xffffffffu){ h6_audio_state=-4; return; }   /* DMA never started */
    if(a==b){ h6_audio_state=-5; return; }                              /* I2S takes no data */
#endif
    wr=(dma_pos()+TARGET)%FRAMES; h6_audio_state=1;
}
/* HDMI audio FIFO events since the last call: bit 0 overflow, bit 1 underflow, bit 2 empty/other */
unsigned h6_audio_hdmi(void)
{
#ifdef H6_TEST_VIRTIO
    return 0;
#else
    const uint8_t v=r8(0x103); if(v)h8(0x103,v);
    return v;
#endif
}
void h6_audio_line(aga_t *core)
{
    static unsigned n; static int16_t lr[2u*512u];
    if(++n<16u)return;                                 /* about once a millisecond */
    n=0;
    int got=aga_audio_pull(core,lr,512,48000);
    if(h6_audio_state!=1||got<=0)return;
    const uint32_t rd=dma_pos(); if(rd==0xffffffffu)return;
    const uint32_t ahead=(wr-rd)%FRAMES;
    if(ahead<96u||ahead>3u*TARGET-400u){ wr=(rd+TARGET)%FRAMES; h6_audio_resyncs++; slack=0; }
    else{                                              /* one sample now and then keeps the distance */
        slack+=ahead>TARGET+300u?1:ahead+300u<TARGET?-1:0;
        if(slack>8){ got--; slack=0; }
        else if(slack<-8 && got<512){ lr[2*got]=lr[2*got-2]; lr[2*got+1]=lr[2*got-1]; got++; slack=0; }
    }
    const uint32_t first=wr;
    for(int i=0;i<got;i++){                            /* left sample first, little endian */
        const uint32_t v=(uint32_t)(uint16_t)lr[2*i]|((uint32_t)(uint16_t)lr[2*i+1]<<16);
        ring[wr]=__builtin_bswap32(v); wr=(wr+1u)%FRAMES;
#ifdef H6_TEST_VIRTIO
        if(h6_test_pcm && h6_test_pcm_n<(2u<<20))h6_test_pcm[h6_test_pcm_n++]=__builtin_bswap32(v);
#endif
    }
    if(wr>first)arm_flush_cache((uintptr_t)(ring+first),(wr-first)*4u);
    else{ arm_flush_cache((uintptr_t)(ring+first),(FRAMES-first)*4u); if(wr)arm_flush_cache((uintptr_t)ring,wr*4u); }
}
