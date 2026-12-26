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
static uint32_t chan __attribute__((unused)); /* DMA channel in use */
#define CH  (DMA+0x100u+0x40u*chan)
#define HC  0x06000000UL
#define FRAMES 4096u                 /* 85 ms ring */
#define TARGET 1200u                 /* 25 ms ahead of the DMA */
uint32_t h6_audio_diag[16];     /* raw registers for the screen */
#define STEP(n) (*(volatile uint32_t*)0x07000114UL=__builtin_bswap32(0xa0d00000u|(n))) /* survives a watchdog reset */
int h6_audio_state,h6_audio_nolock; uint32_t h6_audio_resyncs;
static volatile int i2s_on;     /* a read with its bus clock off hangs the whole chip */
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
/* Linux takes the position from the remaining byte count (0x18); the source address register (0x10)
 * need not move inside a descriptor. by_tx: position from the I2S sample counter instead. */
static int by_tx;
static uint32_t dma_pos(void)
{
    if(by_tx)return (rd32le(I2S+0x28u)/2u+64u)%FRAMES;
    const uint32_t left=rd32le(CH+0x18u);
    return left<=FRAMES*4u?((FRAMES*4u-left)/4u)%FRAMES:0xffffffffu;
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
    STEP(1);
    /* Hardware is reachable only where it is mapped. Without these two lines every access to the DMA
     * and I2S registers went to the 68k bus emulation instead (R59 to R62: reads gave FFFFFFFF). */
    mmu_map(DMA,DMA,0x1000UL,MMU_ACCESS|MMU_NS|MMU_ATTR_DEVICE,0);
    mmu_map(I2S,I2S,0x1000UL,MMU_ACCESS|MMU_NS|MMU_ATTR_DEVICE,0);
    /* PLL_AUDIO: 24 MHz x 24.576 (sigma-delta) / 12 / 2 = 24.576 MHz */
    wr32le(CCU+0x178u,0xc00126e9u);
    /* same order as Linux: divider and lock detector first, then on. Linux allows 70 ms and only
     * warns if the lock bit stays clear, so that is noted here and not treated as a failure. */
    const uint32_t pll=(1u<<29)|(1u<<24)|(11u<<16)|(23u<<8)|1u;
    wr32le(CCU+0x078u,pll); us(10); wr32le(CCU+0x078u,pll|(1u<<31));
    { const uint64_t e=now()+freq()/10u; while(!(rd32le(CCU+0x078u)&(1u<<28)))if(now()>e){ h6_audio_nolock=1; break; } }
    STEP(2);
    us(100);
    wr32le(CCU+0xa14u,1u<<31);                         /* I2S1 module clock = PLL_AUDIO */
    set(CCU+0xa1cu,0,1u<<17); set(CCU+0xa1cu,0,1u<<1); /* I2S1 reset off, bus clock */
    us(10); i2s_on=1;                                  /* only now may its registers be touched */
    STEP(3);
    set(CCU+0x70cu,0,1u<<16); set(CCU+0x70cu,0,1u);    /* DMA reset off, bus clock */
    set(CCU+0x804u,0,1u);                              /* DMA memory clock */
    us(10);
    wr32le(DMA+0x28u,4u);                              /* no clock autogating */
    STEP(4);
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
    STEP(5);
    /* HDMI: 48 kHz stereo PCM, automatic CTS */
    h8(0x3100,0x80); h8(0x4002,(uint8_t)~0x08u);
    h8(0x3205,0); h8(0x3204,0); h8(0x3203,0); h8(0x3202,0); h8(0x3201,6144u>>8); h8(0x3200,6144u&255u);
    h8(0x106e,0x02); h8(0x106f,0xd2);                  /* channel status: 48 kHz, 16 bit */
    h8(0x1063,(uint8_t)(r8(0x1063)&~1u));              /* two channel layout */
    h8(0x1025,(uint8_t)((r8(0x1025)&~0x70u)|0x10u)); h8(0x1027,0);
    h8(0x3206,4); h8(0x3100,0x21); h8(0x3101,0x10); h8(0x3103,0x04);
    h8(0x4001,(uint8_t)(r8(0x4001)&~0x08u));           /* audio clock on */
    h8(0x10b7,(uint8_t)(r8(0x10b7)|0x0bu)); h8(0x10e3,(uint8_t)(r8(0x10e3)|0x1fu)); /* clock, info and sample packets: as in LibreELEC on this box */
    STEP(6);
    /* one descriptor linked to itself: the ring repeats without any help */
    const uint32_t d[6]={(1u<<25)|(1u<<24)|(2u<<22)|(4u<<16)|(1u<<9)|(2u<<6)|1u,ring_pa,(uint32_t)I2S+0x20u,FRAMES*4u,8u,(uint32_t)lp};
    for(unsigned i=0;i<6u;i++)lli[i]=__builtin_bswap32(d[i]);
    arm_flush_cache((uintptr_t)lli,64u);
    set(I2S+0x14u,0,1u<<25); wr32le(I2S+0x28u,0);
    set(I2S+0x00u,0,1u<<2);
    wr32le(CH+0x00u,0); wr32le(CH+0x08u,(uint32_t)lp); wr32le(CH+0x04u,0); wr32le(CH+0x00u,1u);
    set(I2S+0x1cu,0,1u<<7);
    STEP(7);
    /* does it move? */
    int ok=0; unsigned t=0; uint32_t a=0,b=0;
    for(;t<4u;t++){
        us(3000); a=rd32le(CH+0x18u); const uint32_t n0=rd32le(I2S+0x28u); us(5000); b=rd32le(CH+0x18u); const uint32_t n1=rd32le(I2S+0x28u); STEP(8u+t);
        h6_audio_diag[8u+t]=(b<<16)|((n1-n0)&0xffffu);
        if(a!=b && dma_pos()!=0xffffffffu){ ok=1; break; }
        if(n1!=n0){ by_tx=1; ok=1; break; }            /* the sound chip is playing whatever the DMA says */
    }
    {
        const uintptr_t R[8]={CCU+0x078u,CCU+0xa14u,CCU+0x70cu,I2S+0x00u,I2S+0x18u,I2S+0x28u,CH+0x18u,DMA+0x30u};
        for(unsigned i=0;i<8u;i++)h6_audio_diag[i]=rd32le(R[i]);
        h6_audio_diag[12]=rd32le(CH+0x0cu); h6_audio_diag[13]=rd32le(I2S+0x1cu); h6_audio_diag[14]=t; h6_audio_diag[15]=ring_pa;
    }
    STEP(15);
    if(!ok){ h6_audio_state=rd32le(CH+0x10u)?-5:-4; return; }          /* 4: DMA never started, 5: I2S takes no data */
#endif
    wr=(dma_pos()+TARGET)%FRAMES; h6_audio_state=1;
}
/* HDMI audio FIFO events since the last call: bit 0 overflow, bit 1 underflow, bit 2 empty/other */
/* What the HDMI side measures. In automatic mode the controller counts its own clock against
 * the incoming I2S bit clock: CTS is 148500 when the audio clock arrives at 48 kHz. */
uint32_t h6_audio_cts(void)
{
#ifdef H6_TEST_VIRTIO
    return 0;
#else
    return ((uint32_t)(r8(0x3205)&15u)<<16)|((uint32_t)r8(0x3204)<<8)|r8(0x3203);
#endif
}
uint32_t h6_audio_i2s(void)         /* samples the I2S has taken so far */
{
#ifdef H6_TEST_VIRTIO
    return 0;
#else
    return i2s_on?rd32le(I2S+0x28u):0;
#endif
}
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
    /* two short notes 6 s after power-up, mixed in here: proves the HDMI path on its own */
    static uint32_t bt; 
    if(bt<48000u*7u)for(int i=0;i<got;i++,bt++)if(bt>=48000u*6u && bt<48000u*6u+28800u){
        const uint32_t k=bt-48000u*6u,p=(k<14400u?660u:880u)*k%48000u; const int v=p<24000u?(int)p-12000:36000-(int)p;
        const int e=(int)(14400u-k%14400u),a=v*e/28800; for(int c=0;c<2;c++){ int y=lr[2*i+c]+a; lr[2*i+c]=(int16_t)(y>32767?32767:y<-32768?-32768:y); }
    }
    if(h6_audio_state<1||got<=0)return;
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
