/* SPDX-License-Identifier: GPL-2.0-only
 * xHCI host for the TX6's blue USB 3.0 port (Synopsys DWC3 at 0x05200000). Polled, no interrupts.
 * H6 bring-up follows Linux: ccu-sun50i-h6.c, phy-sun50i-usb3.c (PHY values from the Allwinner BSP)
 * and dwc3 host-mode setup. Devices plug straight into the port; hubs behind it are not handled. */
#include <stdint.h>
#include "support.h"
#include "config.h"
#include "mmu.h"
#include "tlsf.h"
#include "h6_xhci.h"
#define VA 0x0e010000UL
#define SZ 0x28000u
#define DCBAA 0x0000u
#define ERST  0x0800u
#define CMDR  0x1000u
#define EVTR  0x2000u
#define INCTX 0x3000u
#define SPARR 0x5000u
#define DEVCTX(s) (0x6000u+0x800u*((s)-1u))
#define EP0R(s)   (0xa000u+0x200u*((s)-1u))
#define EPR(i)    (0xb000u+0x200u*(i))
#define CDATA 0xe000u
#define SPAD  0x10000u
#define EPBUF(i)  (0x20000u+0x800u*(i))
#define SLOTS 8u
#define EPS 16u
static uint32_t pa; static uintptr_t cap,op,rt,db; static unsigned csz,nports,evi,evc,sp_need; static int dead,plug;
typedef struct { uint32_t off; uint16_t i,c,n; } ring_t;
static ring_t cr,r0[SLOTS+1u];
static struct { uint8_t used,slot,dci,done,cc,busy; uint16_t len,got; ring_t r; } ep[EPS];
static uint8_t open_slot[SLOTS+1u],entries[SLOTS+1u],sspeed[SLOTS+1u];
static struct { int cmd,cc; unsigned slot; int c0,cc0; unsigned res; } ev;
static uint64_t now(void){ uint64_t t; __asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(t)); return t; }
static uint64_t freq(void){ uint64_t f; __asm__ volatile("mrs %0,cntfrq_el0":"=r"(f)); return f; }
static void us(uint32_t n){ const uint64_t e=now()+freq()*n/1000000u; while(now()<e){} }
#define ms(n) us((n)*1000u)
static uint32_t rd(uintptr_t a){ return rd32le(a); }
static void wr(uintptr_t a,uint32_t v){ __asm__ volatile("dsb sy"); wr32le(a,v); __asm__ volatile("dsb sy"); }
static void pw(uint32_t o,uint32_t v){ *(volatile uint32_t*)(VA+o)=__builtin_bswap32(v); }
static uint32_t pr(uint32_t o){ return __builtin_bswap32(*(volatile uint32_t*)(VA+o)); }
static void clear(uint32_t o,uint32_t n){ for(uint32_t i=0;i<n;i+=4u)pw(o+i,0); }
static int until(uintptr_t a,uint32_t mask,uint32_t want,unsigned msec)
{
    const uint64_t e=now()+freq()*msec/1000u;
    do{ if((rd(a)&mask)==want)return 0; us(20); }while(now()<e);
    return -1;
}
static void ring_init(ring_t *r,uint32_t off,unsigned n){ clear(off,n*16u); r->off=off; r->i=0; r->c=1; r->n=(uint16_t)n; }
static uint32_t put(ring_t *r,uint32_t a,uint32_t b,uint32_t c,uint32_t d)
{
    const uint32_t o=r->off+16u*r->i; pw(o,a); pw(o+4u,b); pw(o+8u,c); __asm__ volatile("dsb sy"); pw(o+12u,d|r->c);
    if(++r->i==r->n-1u){                                         /* link back to the start, toggle cycle */
        const uint32_t l=r->off+16u*r->i; pw(l,pa+r->off); pw(l+4u,0); pw(l+8u,0); __asm__ volatile("dsb sy"); pw(l+12u,(6u<<10)|2u|r->c); r->i=0; r->c^=1u;
    }
    return pa+o;
}
static void events(void)
{
    for(;;){
        const uint32_t o=EVTR+16u*evi,d=pr(o+12u); if((d&1u)!=evc)return;
        __asm__ volatile("dsb sy"); const uint32_t s=pr(o+8u),type=(d>>10)&63u,cc=s>>24,slot=d>>24;
        if(type==33u){ ev.cmd=1; ev.cc=(int)cc; ev.slot=slot; }
        else if(type==34u)plug=1;
        else if(type==32u){
            const unsigned dci=(d>>16)&31u;
            if(dci==1u){ if(cc==13u)ev.res=s&0xffffffu; else{ ev.c0=1; ev.cc0=(int)cc; } }
            else for(unsigned i=0;i<EPS;i++)if(ep[i].used&&ep[i].slot==slot&&ep[i].dci==dci&&ep[i].busy){
                const unsigned left=s&0xffffffu; ep[i].cc=(uint8_t)cc; ep[i].got=(uint16_t)(left<ep[i].len?ep[i].len-left:0u); ep[i].busy=0; ep[i].done=1;
            }
        }
        if(++evi==256u){ evi=0; evc^=1u; }
        wr(rt+0x38u,(pa+EVTR+16u*evi)|8u); wr(rt+0x3cu,0);
    }
}
static int command(uint32_t a,uint32_t c)
{
    if(dead)return -1;
    ev.cmd=0; put(&cr,a,0,0,c); wr(db,0);
    const uint64_t e=now()+freq(); do{ events(); if(ev.cmd)return ev.cc==1?(int)ev.slot:-ev.cc; us(20); }while(now()<e);
    dead=1; return -100;
}
static uint32_t ictx(unsigned n){ return INCTX+csz*n; }
static void set_deq(unsigned slot,unsigned dci,ring_t *r){ command((pa+r->off+16u*r->i)|r->c,(16u<<10)|(dci<<16)|(slot<<24)); }

void xhc_prepare(void)
{
    uint8_t *m=(uint8_t*)tlsf_malloc_aligned(tlsf,SZ,4096u); if(!m)return;
    memset(m,0,SZ); arm_flush_cache((uintptr_t)m,SZ); pa=(uint32_t)mmu_virt2phys((uintptr_t)m);
    mmu_map(pa,VA,SZ,MMU_ACCESS|MMU_NS|MMU_ATTR_UNCACHED,0);
    mmu_map(0x05200000UL,0x05200000UL,0x20000UL,MMU_ACCESS|MMU_NS|MMU_ATTR_DEVICE,0);
}
int xhc_h6_power(void)
{
    const uintptr_t C=0x03001000UL,P=0x05210000UL,D=0x05200000UL;
#define SET(a,clr,set) wr(a,(rd(a)&~(uint32_t)(clr))|(uint32_t)(set))
    SET(C+0xa8cu,1u<<21,0); SET(C+0xa74u,1u<<30,0); us(50);              /* known state: both in reset */
    SET(C+0xa74u,0,1u<<29); SET(C+0xa74u,0,1u<<30); us(100);
    SET(P+0x20u,0,(3u<<1)|(1u<<24)|(1u<<26)); SET(P+0x14u,0,1u<<6); SET(P+0x00u,0,3u<<12);
    wr(P+0x18u,0x0047fc87u);
    SET(P+0x1cu,(0x3fu<<19)|(0x3fu<<13)|(0x7fu<<6)|(7u<<3)|7u,(0x15u<<19)|(0x20u<<13)|(0x55u<<6)|(7u<<3)|7u);
    SET(C+0xa8cu,0,1u<<5); us(10); SET(C+0xa8cu,0,1u<<21); us(200);
    const uint32_t id=rd(D+0xc120u)>>16; if(id!=0x5533u&&id!=0x3331u&&id!=0x3332u)return -1;
    SET(D+0xc2c0u,1u<<17,0); SET(D+0xc200u,(1u<<6)|(1u<<8),0);              /* PHYs stay awake */
    SET(D+0xc110u,(3u<<12)|(3u<<4)|(1u<<3),1u<<12); ms(20);                 /* host mode */
    return 0;
}
int xhc_start(uintptr_t base)
{
    if(!pa)return -1;
    const uint32_t c0=rd(base); if((c0&0xffu)<0x20u || (c0>>16)<0x90u || (c0>>16)>0x200u)return -2;
    cap=base; op=base+(c0&0xffu); rt=base+(rd(base+0x18u)&~31u); db=base+(rd(base+0x14u)&~3u);
    const uint32_t s1=rd(base+4u),s2=rd(base+8u); csz=rd(base+0x10u)&4u?64u:32u; nports=s1>>24; if(nports>8u)nports=8u;
    sp_need=(((s2>>21)&31u)<<5)|(s2>>27); if(sp_need>16u)return -3;
    if(!(rd(op+8u)&1u))return -4;                                          /* 4 KB pages */
    wr(op,rd(op)&~1u); if(until(op+4u,1u,1u,100u))return -5;
    wr(op,2u); us(100); if(until(op,2u,0,1000u)||until(op+4u,1u<<11,0,1000u))return -6;
    clear(0,0x10000u); dead=0; plug=0;
    for(unsigned i=0;i<EPS;i++)ep[i].used=0;
    for(unsigned i=0;i<=SLOTS;i++)open_slot[i]=0;
    for(unsigned i=0;i<sp_need;i++)pw(SPARR+8u*i,pa+SPAD+4096u*i);
    if(sp_need)pw(DCBAA,pa+SPARR);
    unsigned ns=s1&255u; if(ns>SLOTS)ns=SLOTS;
    wr(op+0x38u,ns); wr(op+0x30u,pa+DCBAA); wr(op+0x34u,0);
    ring_init(&cr,CMDR,256u); wr(op+0x18u,(pa+CMDR)|1u); wr(op+0x1cu,0);
    evi=0; evc=1; pw(ERST,pa+EVTR); pw(ERST+8u,256u);
    wr(rt+0x28u,1u); wr(rt+0x38u,pa+EVTR); wr(rt+0x3cu,0); wr(rt+0x30u,pa+ERST); wr(rt+0x34u,0);
    wr(op,1u); if(until(op+4u,1u,0,100u))return -7;
    for(unsigned p=0;p<nports;p++){ const uintptr_t a=op+0x400u+16u*p; const uint32_t v=rd(a); if(!(v&(1u<<9)))wr(a,(v&0x4e00c3e9u)|(1u<<9)); }
    ms(200); events(); plug=0; return 0;
}
unsigned xhc_ports(void){ return nports; }
#define KEEP 0x4e00ffe9u                 /* bits that a write must not disturb; the change bits and "enabled" clear on 1 */
int xhc_changed(void)
{
    events(); int c=0;
    for(unsigned p=0;p<nports;p++){ const uintptr_t a=op+0x400u+16u*p; const uint32_t v=rd(a); if(v&(0x7fu<<17)){ if(v&(1u<<17))c=1; wr(a,(v&KEEP&~(1u<<4))|(v&(0x7fu<<17))); } }
    plug=0; return c;
}
int xhc_dead(void){ return dead || (rd(op+4u)&0x1005u)!=0; }              /* halted, system or controller error */
int xhc_port_open(unsigned p)
{
    const uintptr_t a=op+0x400u+16u*p; uint32_t v=rd(a);
    if(!(v&1u))return 0;
    ms(100); v=rd(a); if(!(v&1u))return 0;
    if(!(v&2u)){                                                         /* USB 2 speeds need a reset; USB 3 trains by itself */
        wr(a,(v&KEEP)|(1u<<4)); if(until(a,1u<<21,1u<<21,500u))return -1;
        v=rd(a); wr(a,(v&KEEP&~(1u<<4))|(0x7fu<<17)); ms(20); v=rd(a);
    }
    if((v&3u)!=3u)return -2;
    const unsigned sp=(v>>10)&15u,mps=sp==4u?512u:sp==3u?64u:8u;
    const int s=command(0,9u<<10); if(s<=0||s>(int)SLOTS)return -3;
    clear(INCTX,csz*33u); clear(DEVCTX((unsigned)s),0x800u); ring_init(&r0[s],EP0R((unsigned)s),32u);
    pw(DCBAA+8u*(unsigned)s,pa+DEVCTX((unsigned)s));
    pw(INCTX+4u,3u); pw(ictx(1),(sp<<20)|(1u<<27)); pw(ictx(1)+4u,(p+1u)<<16);
    pw(ictx(2)+4u,(3u<<1)|(4u<<3)|(mps<<16)); pw(ictx(2)+8u,(pa+EP0R((unsigned)s))|1u); pw(ictx(2)+16u,8u);
    open_slot[s]=1; entries[s]=1; sspeed[s]=(uint8_t)sp;
    if(command(pa+INCTX,(11u<<10)|((uint32_t)s<<24))<0){ command(0,(10u<<10)|((uint32_t)s<<24)); open_slot[s]=0; return -4; }
    ms(10); return s;
}
void xhc_close_all(void)
{
    for(unsigned i=0;i<EPS;i++)ep[i].used=0;
    for(unsigned s=1;s<=SLOTS;s++)if(open_slot[s]){ command(0,(10u<<10)|(s<<24)); open_slot[s]=0; pw(DCBAA+8u*s,0); }
}
int xhc_mps0(unsigned s,unsigned mps)
{
    if(sspeed[s]==4u)return 0;
    clear(INCTX,csz*33u); pw(INCTX+4u,2u); pw(ictx(2)+4u,(3u<<1)|(4u<<3)|(mps<<16)); pw(ictx(2)+8u,(pa+EP0R(s))|1u); pw(ictx(2)+16u,8u);
    return command(pa+INCTX,(13u<<10)|(s<<24))<0?-1:0;
}
int xhc_control(unsigned s,uint8_t rtp,uint8_t rq,uint16_t val,uint16_t idx,uint16_t len,volatile uint8_t *data)
{
    if(!s||s>SLOTS||!open_slot[s]||dead||len>4096u)return -1;
    ring_t *r=&r0[s]; const unsigned in=rtp>>7;
    events(); ev.c0=0; ev.res=0;
    put(r,rtp|(uint32_t)rq<<8|(uint32_t)val<<16,idx|(uint32_t)len<<16,8u,(2u<<10)|(1u<<6)|((len?(in?3u:2u):0u)<<16));
    if(len)put(r,pa+CDATA,0,len,(3u<<10)|(in<<16)|(1u<<2));
    put(r,0,0,0,(4u<<10)|((len&&in?0u:1u)<<16)|(1u<<5));
    wr(db+4u*s,1u);
    const uint64_t e=now()+freq(); do{ events(); if(ev.c0)break; us(20); }while(now()<e);
    if(ev.c0&&ev.cc0==1){ const unsigned n=len-(ev.res<len?ev.res:len); for(unsigned i=0;in&&i<n;i++)data[i]=*(volatile uint8_t*)(VA+CDATA+i); return (int)n; }
    const int cc=ev.c0?ev.cc0:100;
    command(0,((ev.c0?14u:15u)<<10)|(1u<<16)|(s<<24)); set_deq(s,1u,r);     /* stalled: reset; silent: stop */
    return -cc;
}
static void arm(int i)
{
    ep[i].busy=1; ep[i].done=0; put(&ep[i].r,pa+EPBUF((unsigned)i),0,ep[i].len,(1u<<10)|(1u<<5)|(1u<<2)); wr(db+4u*ep[i].slot,ep[i].dci);
}
int xhc_ep_open(unsigned s,unsigned addr,unsigned mps,unsigned ival)
{
    unsigned i=0; while(i<EPS&&ep[i].used)i++;
    if(i==EPS||!open_slot[s]||!mps||mps>1024u)return -1;
    const unsigned in=addr>>7,dci=(addr&15u)*2u+in; unsigned iv;
    if(sspeed[s]>=3u)iv=ival?(ival>7u?6u:ival-1u):3u;                      /* 125 us units, power of two */
    else{ if(!ival||ival>8u)ival=8u; iv=3u; while(ival>1u){ iv++; ival>>=1; } }
    ring_init(&ep[i].r,EPR(i),32u);
    clear(INCTX,csz*33u); if(dci>entries[s])entries[s]=(uint8_t)dci;
    for(unsigned k=0;k<16u;k+=4u)pw(ictx(1)+k,pr(DEVCTX(s)+k));
    pw(ictx(1),(pr(DEVCTX(s))&0x07ffffffu)|((uint32_t)entries[s]<<27)); pw(ictx(1)+12u,0);
    pw(INCTX+4u,1u|(1u<<dci)); pw(ictx(1u+dci),iv<<16);
    pw(ictx(1u+dci)+4u,(3u<<1)|((in?7u:3u)<<3)|(mps<<16)); pw(ictx(1u+dci)+8u,(pa+EPR(i))|1u); pw(ictx(1u+dci)+16u,mps|(mps<<16));
    if(command(pa+INCTX,(12u<<10)|(s<<24))<0)return -1;
    ep[i].used=1; ep[i].slot=(uint8_t)s; ep[i].dci=(uint8_t)dci; ep[i].len=(uint16_t)mps; ep[i].busy=ep[i].done=0;
    if(in)arm((int)i);
    return (int)i;
}
int xhc_in(int i,uint8_t *d,unsigned max)
{
    if(i<0||!ep[i].used)return 0;
    events(); if(!ep[i].done)return 0;
    unsigned n=0; const unsigned cc=ep[i].cc,s=ep[i].slot,dci=ep[i].dci;
    if(cc==1u||cc==13u){ n=ep[i].got; if(n>max)n=max; for(unsigned k=0;k<n;k++)d[k]=*(volatile uint8_t*)(VA+EPBUF((unsigned)i)+k); }
    else{ command(0,(14u<<10)|(dci<<16)|(s<<24)); set_deq(s,dci,&ep[i].r); if(cc==6u)xhc_control(s,2,1,0,(uint16_t)((dci>>1)|0x80u),0,0); }
    arm(i); return (int)n;
}
int xhc_out(int i,const uint8_t *d,unsigned len)
{
    if(i<0||!ep[i].used||len>1024u)return -1;
    events(); if(ep[i].busy)return -1;                                     /* the last one is still waiting: skip, never block input */
    for(unsigned k=0;k<len;k++)*(volatile uint8_t*)(VA+EPBUF((unsigned)i)+k)=d[k];
    ep[i].busy=1; ep[i].done=0; const unsigned keep=ep[i].len; put(&ep[i].r,pa+EPBUF((unsigned)i),0,len,(1u<<10)|(1u<<5)); wr(db+4u*ep[i].slot,ep[i].dci); (void)keep;
    const uint64_t e=now()+freq()/50u; do{ events(); if(!ep[i].busy)return ep[i].cc==1u?0:-1; us(50); }while(now()<e);
    return -1;
}
