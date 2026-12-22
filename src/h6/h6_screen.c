/* SPDX-License-Identifier: MIT
 * H6 1080p presentation: changed-line copy of the AGA picture (woven when interlaced), status text,
 * and CPU clock setup. */
#include <stdint.h>
#include "support.h"
#include "config.h"
#include "tlsf.h"
#include "h6_screen.h"
#include "h6_ohci_hid.h"
#include "h6_hdd.h"
#include "h6_audio.h"
#define FB 0xffffff904b000000ULL
#define PITCH 7680u
#define W 800u
#define H 286u
extern const uint32_t topaz8_charloc[];
extern const uint8_t topaz8_chardata[];
static uint32_t cpu_mhz;
static int first=1;

/* 64 dependent adds per iteration: one cycle each on Cortex-A53 */
static uint32_t measure_mhz(void)
{
    uint64_t a,b,f,x=0,n=20000;
    __asm__ volatile("mrs %0,cntfrq_el0":"=r"(f));
    __asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(a));
    __asm__ volatile("1: .rept 64\n add %0,%0,#1\n .endr\n subs %1,%1,#1\n b.ne 1b":"+r"(x),"+r"(n)::"cc");
    __asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(b));
    return b>a?(uint32_t)((x+x/64u)*(f/1000000u)/(b-a)):0;
}
static void us(uint32_t n)
{
    uint64_t f,e,t; __asm__ volatile("mrs %0,cntfrq_el0":"=r"(f)); __asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(e));
    e+=f*n/1000000u; do{ __asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(t)); }while(t<e);
}
/* PLL_CPUX = 24 MHz * N. 1488 MHz needs at most 1.06 V in the board's own OPP table;
 * TX6 has a fixed 1.135 V supply. CPU runs from the 24 MHz crystal while relocking. */
void h6_cpu_speed_init(void)
{
    const uintptr_t PLL=0x03001000UL,MUX=0x03001500UL;
    const uint32_t pll=rd32le(PLL),mux=rd32le(MUX);
    /* only touch a PLL that is enabled, locked, undivided and already drives the CPU */
    if((pll&0x90000000u)==0x90000000u && !(pll&0x00030003u) && ((mux>>24)&3u)==3u && ((pll>>8)&255u)<61u){
        wr32le(MUX,mux&~(3u<<24)); __asm__ volatile("dsb sy; isb"); us(5);
        wr32le(PLL,(pll&~(1u<<29)&~0xff00u)|(61u<<8));
        wr32le(PLL,((pll|(1u<<29))&~0xff00u)|(61u<<8)); __asm__ volatile("dsb sy; isb");
        unsigned k=0; us(20);
        while(!(rd32le(PLL)&(1u<<28)) && ++k<500u)us(10);
        if(k>=500u){ wr32le(PLL,pll); us(500); }           /* no lock: back to boot speed */
        us(20); wr32le(MUX,mux); __asm__ volatile("dsb sy; isb"); us(5);
    }
    cpu_mhz=measure_mhz();
}

/* One hires pixel is 2 screen pixels wide and one PAL line 4 high (2 for each line of an
 * interlaced picture): 640x256 and 640x512 both come out 1280x1024 with square geometry.
 * 270 of the 286 lines fit; the standard 640x256 window is centred. */
#define PX 92u
#define TOP 11u
#define ROWS 270u
static uint32_t *shadow; static int shown_woven=-1;
/* allocated before CPU1 starts: the allocator is not shared between cores */
void h6_screen_init(void){ shadow=(uint32_t*)tlsf_malloc_aligned(tlsf,W*2u*ROWS*4u,64u); }
void h6_screen_update(const uint32_t *px,int woven)
{
    if(!px||!shadow)return;
    if(first){ /* clear the splash screen once */
        uint64_t *p=(uint64_t*)FB; for(unsigned i=0;i<PITCH*1080u/8u;i++)p[i]=0;
        arm_flush_cache(FB,PITCH*1080u);
    }
    const int all=first||woven!=shown_woven; const unsigned rows=woven?2u*ROWS:ROWS,rep=woven?2u:4u;
    px+=(woven?2u*TOP:TOP)*W; shown_woven=woven;
    for(unsigned y=0;y<rows;y++,px+=W){
        const uint64_t *s=(const uint64_t*)px; uint64_t *d=(uint64_t*)(shadow+y*W); unsigned i=0;
        if(!all){ while(i<W/2u && s[i]==d[i])i++; if(i==W/2u)continue; }
        for(i=0;i<W/2u;i++)d[i]=s[i];
        uint64_t *o=(uint64_t*)(FB+rep*y*(uint64_t)PITCH+PX*4u);
        for(i=0;i<W;i++){ const uint32_t v=__builtin_bswap32(px[i]); o[i]=(uint64_t)v<<32|v; }
        arm_flush_cache((uintptr_t)o,W*8u);
        for(unsigned r=1;r<rep;r++){
            uint64_t *q=(uint64_t*)((uintptr_t)o+r*PITCH);
            for(i=0;i<W;i++)q[i]=o[i];
            arm_flush_cache((uintptr_t)q,W*8u);
        }
    }
    first=0;
}
static unsigned put(char *o,unsigned l,const char *s){ while(*s)o[l++]=*s++; return l; }
static unsigned dec(char *o,unsigned l,uint32_t v){ char t[12]; unsigned n=0; do{ t[n++]=(char)('0'+v%10u); v/=10u; }while(v); while(n)o[l++]=t[--n]; return l; }
/* small text in the black border right of the picture */
#define COLS 22u
#define LINES 8u
static void text(unsigned n,char *s,unsigned l)
{
    static char old[LINES][COLS];
    while(l<COLS)s[l++]=' ';
    for(unsigned c=0;c<COLS;c++){
        if(s[c]==old[n][c])continue;
        old[n][c]=s[c];
        const uint8_t *g=&topaz8_chardata[(topaz8_charloc[(uint8_t)s[c]-32u]>>16)>>3];
        for(unsigned y=0;y<16u;y++){
            uint32_t *o=(uint32_t*)(FB+(920u+18u*n+y)*(uint64_t)PITCH+(1712u+8u*c)*4u);
            const uint8_t bits=g[(y/2u)*192u];
            for(unsigned x=0;x<8u;x++)o[x]=(bits&(0x80u>>x))?0x708090ffu:0x000000ffu;
            arm_flush_cache((uintptr_t)o,32u);
        }
    }
}
void h6_screen_status(uint32_t fps10,uint32_t fast_mb,int cores,uint32_t pc)
{
    char s[80]; unsigned l;
    if(first)return; /* splash still on screen */
    l=put(s,0,"R59 "); l=dec(s,l,cpu_mhz); l=put(s,l,"MHZ X"); s[l++]=(char)('0'+cores); text(0,s,l);
    l=put(s,0,"AGA "); l=dec(s,l,fps10/10u); s[l++]='.'; s[l++]=(char)('0'+fps10%10u); l=put(s,l,"FPS"); if(shown_woven>0)l=put(s,l," LACE"); text(1,s,l);
    l=put(s,0,"FAST "); l=dec(s,l,fast_mb); l=put(s,l,"M"); text(2,s,l);
    { char u[48]; h6_usb_status(u,sizeof(u)); l=0; while(u[l]&&l<COLS){ s[l]=u[l]; l++; } text(3,s,l); }
    l=put(s,0,"HD ");
    if(h6_hdd_state==1){ l=dec(s,l,h6_hdd_reads/2048u); l=put(s,l,"M"); if(h6_hdd_errors){ l=put(s,l," ERR"); l=dec(s,l,h6_hdd_errors); } }
    else if(!h6_hdd_state)l=put(s,l,"NONE"); else { l=put(s,l,"E"); l=dec(s,l,(uint32_t)-h6_hdd_state); }
    text(4,s,l);
    l=put(s,0,"SND ");
    if(h6_audio_state==1){ l=put(s,l,"OK"); if(h6_audio_resyncs){ l=put(s,l," R"); l=dec(s,l,h6_audio_resyncs%100000u); } const unsigned q=h6_audio_hdmi(); if(q){ l=put(s,l," H"); l=dec(s,l,q); } }
    else if(!h6_audio_state)l=put(s,l,"OFF"); else { l=put(s,l,"E"); l=dec(s,l,(uint32_t)-h6_audio_state); }
    text(5,s,l);
    l=put(s,0,"PC "); for(int i=28;i>=0;i-=4)s[l++]="0123456789ABCDEF"[(pc>>i)&15u];
    text(6,s,l);
}
