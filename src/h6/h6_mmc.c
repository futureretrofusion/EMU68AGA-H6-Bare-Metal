/* SPDX-License-Identifier: GPL-2.0-or-later
 * Allwinner SMHC (SD slot) sector reads by PIO. Sequence follows U-Boot sunxi_mmc.c.
 * U-Boot has just loaded this kernel from the same card, so its clocks, pins, timing and
 * card state are used as they are; a full card start-up only follows if that fails.
 * There is deliberately no write command in this file.
 */
#include <stdint.h>
#include "h6_mmc.h"
#ifdef H6_MMC_HOSTTEST
#include "hosttest.h"
#else
#include "support.h"
static uint64_t now(void){ uint64_t t; __asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(t)); return t; }
static uint64_t freq(void){ uint64_t f; __asm__ volatile("mrs %0,cntfrq_el0":"=r"(f)); return f; }
#define BASE 0x04020000UL
#define FIFO 0x200u
#define CCU 0x03001000UL
static void mclk(uint32_t hz)
{   /* hidden /2 post divider: 24 MHz crystal, or PERIPH0(2x)=1200 MHz */
    if(hz<=400000u)wr32le(CCU+0x830,(1u<<31)|(2u<<8)|14u);              /* 24/2/4/15 = 200 kHz */
    else wr32le(CCU+0x830,(1u<<31)|(1u<<24)|(1u<<8)|14u);              /* 1200/2/2/15 = 20 MHz */
}
#endif
static uint32_t rd(unsigned r){ return rd32le(BASE+r); }
static void wr(unsigned r,uint32_t v){ wr32le(BASE+r,v); }
static uint64_t tick_ms;
#define ERRBITS 0xbbc2u
static int rint(uint32_t bit,unsigned ms)
{
    const uint64_t e=now()+tick_ms*ms;
    for(;;){ const uint32_t s=rd(0x38); if(s&ERRBITS)return -1; if(s&bit)return 0; if(now()>e)return -2; }
}
static int clk_update(void)
{
    const uint64_t e=now()+tick_ms*500u; wr(0x18,(1u<<31)|(1u<<21)|(1u<<13));
    while(rd(0x18)&(1u<<31))if(now()>e)return -1;
    wr(0x38,rd(0x38)); return 0;
}
static void recover(void)
{
    wr(0x00,7u); const uint64_t e=now()+tick_ms*20u; while((rd(0)&7u) && now()<e){}
    clk_update(); wr(0x38,0xffffffffu);
}
/* flags: 0x40 response, 0x80 long, 0x100 check CRC */
static int cmd(unsigned idx,uint32_t arg,uint32_t flags)
{
    wr(0x38,0xffffffffu); wr(0x1c,arg); wr(0x18,(1u<<31)|flags|idx);
    int r=rint(4u,500); if(r)recover();
    wr(0x38,0xffffffffu); return r;
}
static int read_once(uint32_t lba,unsigned n,void *dst)
{
    uint32_t *d=(uint32_t*)dst; const unsigned words=n*128u; unsigned i=0; int r=0;
    const uint64_t b=now()+tick_ms*500u;
    while(rd(0x3c)&(1u<<9))if(now()>b)return -3;                        /* card still busy */
    wr(0x00,rd(0)|2u); { const uint64_t e=now()+tick_ms*20u; while((rd(0)&2u) && now()<e){} }
    wr(0x00,rd(0)|(1u<<31)); wr(0x38,0xffffffffu);
    wr(0x10,512u); wr(0x14,n*512u); wr(0x1c,lba);
    wr(0x18,(1u<<31)|(1u<<13)|(1u<<9)|0x140u|(n>1?(1u<<12)|18u:17u));
    uint64_t e=now()+tick_ms*1000u;
    while(i<words){
        const uint32_t s=rd(0x3c);
        if(s&4u){ if((rd(0x38)&ERRBITS)||now()>e){ r=-4; break; } continue; }
        unsigned l=(s>>17)&0x3fffu; if(!l)l=1; if(l>words-i)l=words-i;
        while(l--)d[i++]=fifo_read(BASE+FIFO);
        e=now()+tick_ms*1000u;
    }
    if(!r)r=rint(4u,500);
    if(!r)r=rint(n>1?(1u<<14):8u,500);
    if(r)recover();
    wr(0x38,0xffffffffu); return r;
}
static int card_start(void)
{
    int r; uint32_t rca,v2=0;
    wr(0x00,7u); { const uint64_t e=now()+tick_ms*20u; while((rd(0)&7u) && now()<e){} }
    wr(0x04,0); clk_update(); mclk(400000); wr(0x04,1u<<16); if(clk_update())return -10;
    wr(0x0c,0); { const uint64_t e=now()+tick_ms*5u; while(now()<e){} }
    if(cmd(0,0,1u<<15))return -11;
    if(!cmd(8,0x1aa,0x140) )v2=(rd(0x20)&0xff)==0xaa;
    const uint64_t e=now()+tick_ms*1500u;
    for(;;){
        if(cmd(55,0,0x140))return -12;
        if(cmd(41,0x00300000u|(v2?0x40000000u:0),0x40))return -13;
        if(rd(0x20)&0x80000000u)break;
        if(now()>e)return -14;
    }
    if(!(rd(0x20)&0x40000000u))return -15;                              /* block addressed cards only */
    if(cmd(2,0,0x1c0))return -16;
    if(cmd(3,0,0x140))return -17;
    rca=rd(0x20)&0xffff0000u;
    wr(0x04,0); clk_update(); mclk(25000000); wr(0x04,1u<<16); if(clk_update())return -18;
    if((r=cmd(7,rca,0x140)))return -19;
    if(cmd(55,rca,0x140)||cmd(6,2,0x140))return -20;
    wr(0x0c,1);
    return cmd(16,512,0x140)?-21:0;
}
int h6_mmc_restarts;
int h6_mmc_init(void)
{
    static uint32_t probe[128] __attribute__((aligned(64)));
    tick_ms=freq()/1000u;
    for(int t=0;t<2;t++){
        if(!read_once(0,1,probe) && ((uint8_t*)probe)[510]==0x55 && ((uint8_t*)probe)[511]==0xaa)return 0;
        if(t)break;
        h6_mmc_restarts++; const int r=card_start(); if(r)return r;
    }
    return -1;
}
int h6_mmc_read(uint32_t lba,unsigned n,void *dst)
{
    for(int t=0;t<4;t++){
        if(!read_once(lba,n,dst))return 0;
        if(t==2){ h6_mmc_restarts++; if(card_start())return -1; }
    }
    return -1;
}
