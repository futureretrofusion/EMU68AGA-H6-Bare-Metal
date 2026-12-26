/* SPDX-License-Identifier: MPL-2.0
 * What Emu68's Amiga tools expect to find: devicetree.resource and the Raspberry Pi property mailbox.
 * WHDLoad-Wrapper picks its per-game database from /emu68 variant and the board revision, EmuControl
 * refuses to run without the resource. The tree is deliberately tiny, so that no Pi driver finds
 * hardware in it: no /memory (the resource would add it to the free list), no /soc. */
#include <stdint.h>
#include "support.h"
#include "h6_dt.h"
#define devicetree_resource h6_dt_module
#define devicetree_resource_len h6_dt_module_len
static
#include "../boards/devicetree.resource.h"
#define CODE 0x1000u                    /* the module looks for the tree right behind its one hunk */
extern void *h6_guest_ptr(uint32_t,uint32_t);
extern uint32_t h6_cpu_hz(void);
static void s32(uint8_t *p,uint32_t v){ p[0]=(uint8_t)(v>>24);p[1]=(uint8_t)(v>>16);p[2]=(uint8_t)(v>>8);p[3]=(uint8_t)v; }
static uint32_t g32(const uint8_t *p){ return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3]; }

/* ---- flattened tree ---- */
static uint8_t *fp; static char names[160]; static uint32_t nlen;
static void w32(uint32_t v){ s32(fp,v); fp+=4; }
static void wbytes(const void *d,uint32_t n){ const uint8_t *s=(const uint8_t*)d; for(uint32_t i=0;i<((n+3u)&~3u);i++)*fp++=i<n?s[i]:0; }
static uint32_t slen(const char *s){ uint32_t n=0; while(s[n])n++; return n; }
static void node(const char *n){ w32(1); wbytes(n,slen(n)+1u); }
static void prop(const char *n,const void *d,uint32_t l)
{
    w32(3); w32(l); w32(nlen); wbytes(d,l);
    const uint32_t k=slen(n)+1u; for(uint32_t i=0;i<k;i++)names[nlen++]=n[i];
}
static void text(const char *n,const char *v){ prop(n,v,slen(v)+1u); }
static void cell(const char *n,uint32_t v){ uint8_t b[4]; s32(b,v); prop(n,b,4); }
static void end(void){ w32(2); }
static void tree(uint8_t *t)
{
    uint8_t reg[8]; s32(reg,H6_MBOX); s32(reg+4,0x40);
    nlen=0; fp=t+40; for(unsigned i=0;i<4;i++)w32(0);          /* header, empty reservation list */
    uint8_t *const st=fp;
    node("");
      cell("#address-cells",1); cell("#size-cells",1);
      text("model","Emu68 StormAGA, Allwinner H6"); text("compatible","allwinner,sun50i-h6");
      node("aliases"); text("mailbox","/mailbox"); end();
      node("chosen"); text("bootargs",""); end();
      node("emu68"); text("variant","pistorm32lite"); text("idstring","Emu68 StormAGA H6"); end();
      node("mailbox"); prop("reg",reg,8); end();
    end(); w32(9);
    uint8_t *const sn=fp; wbytes(names,nlen);
    s32(t,0xd00dfeedu); s32(t+4,(uint32_t)(fp-t)); s32(t+8,(uint32_t)(st-t)); s32(t+12,(uint32_t)(sn-t));
    s32(t+16,40); s32(t+20,17); s32(t+24,16); s32(t+28,0); s32(t+32,nlen); s32(t+36,(uint32_t)(sn-st));
}
/* The stock module is made to run from its own Zorro III board after expansion.library is up. Here
 * Kickstart starts it from $F00000 with nothing configured, so four things change. */
void h6_dt_install(uint8_t *rom,uint32_t ga)
{
    const uint8_t *f=h6_dt_module;
    if(g32(f)!=0x3f3u||g32(f+24)!=0x3e9u||g32(f+28)!=CODE/4u||g32(f+32+CODE)!=0x3ecu||g32(f+36+CODE)!=25u)return;
    if(f[32+0x0d]!=0x7f||g32(f+32+0x37c)!=0x2f024eb9u||g32(f+32+0x356)!=0x41fafef7u||g32(f+32+0x392)!=0xdefc0010u)return;
    for(uint32_t i=0;i<CODE;i++)rom[i]=f[32+i];
    for(uint32_t i=0;i<25u;i++){ const uint32_t o=g32(f+44+CODE+4u*i); if(o<=CODE-4u)s32(rom+o,g32(rom+o)+ga); }
    rom[0x0d]=4;                                             /* priority: after expansion.library (110) */
    for(uint32_t i=0x356;i<0x362;i+=2){ rom[i]=0x4e; rom[i+1]=0x71; }  /* no text to a Pi debug port */
    for(uint32_t i=0x37e;i<0x392;i+=2){ rom[i]=0x4e; rom[i+1]=0x71; }  /* no /memory walk; there is no ConfigDev,
                                                                        * the writes would hit vectors 3 and 11 */
    tree(rom+CODE);
}

/* ---- property mailbox, little endian as on a Pi ---- */
static uint32_t reply; static int full;
/* Clock and turbo requests (Emu68Info SETCLOCKRATE, SETTURBO) slow down the 68k only: the four cores share
 * one clock and the chipset needs all of it. The core is the Pi 3's (Cortex-A53), so MHz mean the same. */
static uint32_t slow_hz; volatile uint32_t h6_slow_ticks;    /* ticks of the 24 MHz counter per 64 us scanline */
void h6_slow_set(uint32_t hz)
{
    const uint32_t full_hz=h6_cpu_hz();
    if(!hz || hz>=full_hz)slow_hz=h6_slow_ticks=0;
    else{ if(hz<600000000u)hz=600000000u; slow_hz=hz; h6_slow_ticks=1536u-(uint32_t)((uint64_t)hz*1536u/full_hz); }
}
static uint32_t l32(const uint8_t *p){ return (uint32_t)p[3]<<24|(uint32_t)p[2]<<16|(uint32_t)p[1]<<8|p[0]; }
static void sl32(uint8_t *p,uint32_t v){ p[3]=(uint8_t)(v>>24);p[2]=(uint8_t)(v>>16);p[1]=(uint8_t)(v>>8);p[0]=(uint8_t)v; }
static void request(uint32_t ga)
{
    uint8_t *b=(uint8_t*)h6_guest_ptr(ga,12); if(!b)return;
    const uint32_t size=l32(b); if(size<12u||size>4096u||!h6_guest_ptr(ga,size))return;
    for(uint32_t o=8;o+12u<=size;){
        const uint32_t tag=l32(b+o),room=l32(b+o+4); uint8_t *d=b+o+12; uint32_t n=0;
        if(!tag||room>size-o-12u)break;
        switch(tag){
        case 0x00010001: n=4; if(room>=4)sl32(d,0); break;                 /* board model */
        case 0x00010002: n=4; if(room>=4)sl32(d,0xa02082u); break;         /* revision: Pi 3B, selects the RPi3 database */
        case 0x00010003: n=6; if(room>=6)for(unsigned i=0;i<6;i++)d[i]=0; break;
        case 0x00010004: n=8; if(room>=8){ sl32(d,0); sl32(d+4,0); } break;
        case 0x00030002: case 0x00030004: case 0x00030007: case 0x00030047: /* clock rates: ours, also after */
        case 0x00038002: n=8;                                               /* a request to change it */
            if(room>=8){ if(tag==0x00038002u && l32(d)==3u)h6_slow_set(l32(d+4));
                sl32(d+4,l32(d)!=3u?0:tag!=0x00030004u && slow_hz?slow_hz:h6_cpu_hz()); }
            break;
        case 0x00038009: if(room>=8)h6_slow_set(l32(d+4)?0u:600000000u); /* turbo off: 600 MHz, as on a Pi 3 */
            /* fall through */
        case 0x00030009: n=8; if(room>=8)sl32(d+4,slow_hz?0u:1u); break;
        default: break;
        }
        if(n)sl32(b+o+8,0x80000000u|n);
        o+=12u+((room+3u)&~3u);
    }
    sl32(b+4,0x80000000u);
}
int h6_mbox_mmio(unsigned a,int n,uint64_t *v,int wr)
{
    if(n!=4)return 0;
    const unsigned r=a&0xffu;
    if(wr){ if(r==0x20u){ reply=__builtin_bswap32((uint32_t)*v); if((reply&15u)==8u)request(reply&~15u); full=1; } return 1; }
    uint32_t x=0;
    if(r==0x18u)x=full?0:0x40000000u;                       /* never full, empty until something was sent */
    else if(!r){ x=reply; full=0; }
    *v=__builtin_bswap32(x); return 1;
}
