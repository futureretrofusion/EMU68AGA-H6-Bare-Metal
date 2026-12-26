/* SPDX-License-Identifier: MIT
 * Allwinner H6 bare-metal USB: OHCI host + boot-protocol HID (mouse, keyboard, hubs).
 * EHCI CONFIGFLAG stays 0, so both USB 2.0 ports belong to their OHCI companions and
 * every device (high-speed hubs included) runs at full/low speed. No interrupts used:
 * h6_usb_poll() is called from the scanline tick.
 * Clock/reset/PHY sequence follows Linux ccu-sun50i-h6 + phy-sun4i-usb (h6 config).
 */
#include <stdint.h>
#include "support.h"
#include "config.h"
#include "mmu.h"
#include "tlsf.h"
#include "h6_ohci_hid.h"
#include "h6_pad.h"
#include "h6_xhci.h"

/* Emulator harness patches this word with the address of a PCI OHCI. Unused on H6. */
volatile uint32_t h6_ohci_extra __attribute__((section(".data")))=0x4f484349u;

#define POOL_VA 0x0e000000UL
#define POOL_SZ 0x6000u
#define MAXEP 12
enum { K_NONE,K_KBD,K_MOUSE,K_HUB,K_PAD,K_HIDX }; /* HIDX: other HID, a pad if its report descriptor says so */

/* OHCI registers */
#define R_CTL 0x04
#define R_CMD 0x08
#define R_IST 0x0c
#define R_IDIS 0x14
#define R_HCCA 0x18
#define R_CHEAD 0x20
#define R_CCUR 0x24
#define R_BHEAD 0x28
#define R_FMI 0x34
#define R_FMN 0x3c
#define R_PST 0x40
#define R_RHA 0x48
#define R_RHS 0x50
#define R_RHP 0x54

typedef struct { uint8_t kind,addr,cur,len; uint8_t last[8]; int8_t pad; uint8_t ptype,out,tog,led,step; uint64_t ask; int8_t xi,xo; uint8_t omps; } ep_t;
typedef struct {
    uintptr_t base; uint32_t pool; uint8_t ndp,nextaddr,nep,err; ep_t ep[MAXEP];
    uint8_t rescan,tries; uint64_t retry_at;
    uint8_t x,cur;                 /* x: the USB 3.0 port, driven by h6_xhci.c; cur: its device being set up */
} hc_t;
static hc_t hc[3];
static unsigned nhc;
static uint32_t pool_pa;
static char pname[3];

/* what is plugged in, for the screen: ids, first interface, what it was taken for */
static struct { uint16_t vid,pid; uint8_t cls,sub,proto,as; } seen[5]; static unsigned nseen;
static uint8_t padraw[16]; static unsigned padlen,padcount;
static uint32_t rr(hc_t *h,unsigned r){ return rd32le(h->base+r); }
static void rw(hc_t *h,unsigned r,uint32_t v){ wr32le(h->base+r,v); __asm__ volatile("dsb sy"); }
static uint64_t now(void){ uint64_t t; __asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(t)); return t; }
static uint64_t freq(void){ uint64_t f; __asm__ volatile("mrs %0,cntfrq_el0":"=r"(f)); return f; }
static void us(uint32_t n){ uint64_t e=now()+freq()*n/1000000u; while(now()<e){} }
#define ms(n) us((n)*1000u)

/* per-controller pool layout (0x2000 bytes): 0 HCCA, 0x100 control ED, 0x120 int EDs,
 * 0x400 control TDs, 0x480 int TDs, 0x800 int buffers, 0xc00 setup, 0x1000 data */
static uintptr_t va(hc_t *h,uint32_t o){ return POOL_VA+(h->pool-pool_pa)+o; }
static void pw(hc_t *h,uint32_t o,uint32_t v){ *(volatile uint32_t*)va(h,o)=__builtin_bswap32(v); }
static uint32_t pr(hc_t *h,uint32_t o){ return __builtin_bswap32(*(volatile uint32_t*)va(h,o)); }
static uint8_t pb(hc_t *h,uint32_t o){ return *(volatile uint8_t*)va(h,o); }
static void wmb(void){ __asm__ volatile("dsb sy":::"memory"); }
#define ED0 0x100u
#define EDI(i) (0x120u+16u*(i))
#define TDC(i) (0x400u+16u*(i))
#define TDI(i,k) (0x480u+32u*(i)+16u*(k))
#define IBUF(i) (0x800u+64u*(i))
#define SBUF 0xc00u
#define DBUF 0x1000u

static void td(hc_t *h,uint32_t o,uint32_t flags,uint32_t buf,uint32_t len,uint32_t next)
{
    pw(h,o,0xf0e00000u|flags);
    pw(h,o+4,len?h->pool+buf:0);
    pw(h,o+8,h->pool+next);
    pw(h,o+12,len?h->pool+buf+len-1:0);
}
/* The controller's own frame counter is the time base for transfers; the wall clock
 * only bounds the wait if the counter stops. */
static uint32_t frame(hc_t *h){ return rr(h,R_FMN)&0xffffu; }
static void frames(hc_t *h,uint32_t n)
{
    const uint32_t a=frame(h); const uint64_t e=now()+freq()*2u;
    while(((frame(h)-a)&0xffffu)<n && now()<e)us(200);
}
/* returns received/sent data length, or -(condition code), -100 on timeout */
static int control(hc_t *h,unsigned addr,int ls,unsigned mps,uint8_t rt,uint8_t rq,uint16_t val,uint16_t idx,uint16_t len)
{
    if(h->x)return xhc_control(addr?addr:h->cur,rt,rq,val,idx,len,(volatile uint8_t*)va(h,DBUF));
    rw(h,R_CTL,rr(h,R_CTL)&~0x10u); frames(h,2);       /* control list off, let the frame pass */
    volatile uint8_t *s=(volatile uint8_t*)va(h,SBUF);
    s[0]=rt;s[1]=rq;s[2]=(uint8_t)val;s[3]=(uint8_t)(val>>8);s[4]=(uint8_t)idx;s[5]=(uint8_t)(idx>>8);s[6]=(uint8_t)len;s[7]=(uint8_t)(len>>8);
    unsigned n=0; const int in=rt&0x80;
    td(h,TDC(n),(0u<<19)|(2u<<24),SBUF,8,TDC(n+1)); n++;
    if(len){ td(h,TDC(n),((in?2u:1u)<<19)|(3u<<24)|(1u<<18),DBUF,len,TDC(n+1)); n++; }
    td(h,TDC(n),((in&&len?1u:2u)<<19)|(3u<<24),0,0,TDC(n+1)); n++;
    pw(h,ED0,addr|(ls?1u<<13:0)|(mps<<16));
    pw(h,ED0+4,h->pool+TDC(n)); pw(h,ED0+8,h->pool+TDC(0)); pw(h,ED0+12,0); wmb();
    rw(h,R_CHEAD,h->pool+ED0); rw(h,R_CCUR,0);
    rw(h,R_CTL,rr(h,R_CTL)|0x10u); rw(h,R_CMD,2);
    const uint32_t f0=frame(h); const uint64_t e=now()+freq()*2u; uint32_t hd;
    do{ hd=pr(h,ED0+8); if((hd&1u)||(hd&~15u)==h->pool+TDC(n))break; us(200); }while(((frame(h)-f0)&0xffffu)<300u && now()<e);
    us(100); hd=pr(h,ED0+8);
    rw(h,R_CTL,rr(h,R_CTL)&~0x10u);
    if((hd&~15u)!=h->pool+TDC(n)||(hd&1u)){
        frames(h,2);
        for(unsigned i=0;i<n;i++){ uint32_t cc=pr(h,TDC(i))>>28; if(cc && cc<14)return -(int)cc; }
        return -100;
    }
    if(!len)return 0;
    uint32_t cbp=pr(h,TDC(1)+4); return cbp?(int)(cbp-(h->pool+DBUF)):(int)len;
}
static unsigned ep_ival;                /* bInterval of the endpoint being added */
static void add_ep(hc_t *h,unsigned kind,unsigned addr,int ls,unsigned epn,unsigned mps)
{
    if(h->nep>=MAXEP)return;
    if(h->x){
        ep_t *q=&h->ep[h->nep]; memset(q,0,sizeof(*q)); q->kind=(uint8_t)kind; q->addr=(uint8_t)addr; q->xo=-1;
        q->xi=(int8_t)xhc_ep_open(addr,epn|0x80u,mps,ep_ival); h->nep++; return;
    }
    unsigned i=h->nep; if(mps>64)mps=64; if(!mps)mps=8;
    ep_t *p=&h->ep[i]; memset(p,0,sizeof(*p)); p->kind=(uint8_t)kind; p->addr=(uint8_t)addr; p->len=(uint8_t)mps;
    td(h,TDI(i,0),(2u<<19)|(1u<<18),IBUF(i),mps,TDI(i,1)); /* T=0: toggle carried by the ED */
    td(h,TDI(i,1),0,0,0,TDI(i,0));
    pw(h,EDI(i),addr|(epn<<7)|(2u<<11)|(ls?1u<<13:0)|(mps<<16));
    pw(h,EDI(i)+4,h->pool+TDI(i,1)); pw(h,EDI(i)+8,h->pool+TDI(i,0)); pw(h,EDI(i)+12,0); wmb();
    if(i)pw(h,EDI(i-1)+12,h->pool+EDI(i)); else for(unsigned k=0;k<32;k++)pw(h,4*k,h->pool+EDI(0));
    wmb(); h->nep++;
}
/* one interrupt OUT packet, sent through the control list; a silent device costs 20 ms at most */
static void send_out(hc_t *h,ep_t *p,const uint8_t *d,unsigned len)
{
    if(!p->out)return;
    if(h->x){ if(p->xo<0)p->xo=(int8_t)xhc_ep_open(p->addr,p->out,p->omps?p->omps:32u,8u); xhc_out(p->xo,d,len); return; }
    rw(h,R_CTL,rr(h,R_CTL)&~0x10u); frames(h,2);
    volatile uint8_t *s=(volatile uint8_t*)va(h,SBUF); for(unsigned i=0;i<len;i++)s[i]=d[i];
    td(h,TDC(0),(1u<<19)|((2u|p->tog)<<24),SBUF,len,TDC(1));
    pw(h,ED0,p->addr|((uint32_t)p->out<<7)|(64u<<16));
    pw(h,ED0+4,h->pool+TDC(1)); pw(h,ED0+8,h->pool+TDC(0)); pw(h,ED0+12,0); wmb();
    rw(h,R_CHEAD,h->pool+ED0); rw(h,R_CCUR,0); rw(h,R_CTL,rr(h,R_CTL)|0x10u); rw(h,R_CMD,2);
    const uint32_t f0=frame(h); const uint64_t e=now()+freq()/10u; uint32_t hd;
    do{ hd=pr(h,ED0+8); if((hd&1u)||(hd&~15u)==h->pool+TDC(1))break; us(100); }while(((frame(h)-f0)&0xffffu)<20u && now()<e);
    rw(h,R_CTL,rr(h,R_CTL)&~0x10u); frames(h,2);
    if((pr(h,ED0+8)&~14u)==h->pool+TDC(1))p->tog^=1u;
}
static int enumerate(hc_t *h,int ls,unsigned depth);
static int hub_setup(hc_t *h,unsigned addr,unsigned mps,unsigned depth)
{
    int r=control(h,addr,0,mps,0xa0,6,0x2900,0,9); if(r<7)return 0x50;
    unsigned ports=pb(h,DBUF+2),good=pb(h,DBUF+5)*2u; if(ports>8)ports=8;
    for(unsigned p=1;p<=ports;p++)control(h,addr,0,mps,0x23,3,8,(uint16_t)p,0);
    ms(good+100);
    for(unsigned p=1;p<=ports;p++){
        if(control(h,addr,0,mps,0xa3,0,0,(uint16_t)p,4)<4)continue;
        if(pb(h,DBUF)&1){
            control(h,addr,0,mps,0x23,3,4,(uint16_t)p,0);
            for(unsigned k=0;k<20;k++){ ms(10); if(control(h,addr,0,mps,0xa3,0,0,(uint16_t)p,4)==4 && !(pb(h,DBUF)&0x10) && (pb(h,DBUF+2)&0x10))break; }
            ms(12);
            const int dls=(pb(h,DBUF+1)>>1)&1,en=pb(h,DBUF)&2;
            if(en){ int e=enumerate(h,dls,depth+1); if(e)h->err=(uint8_t)e; }
        }
        for(unsigned f=16;f<=20;f++)control(h,addr,0,mps,0x23,1,(uint16_t)f,(uint16_t)p,0);
    }
    return 0;
}
/* device sits at address 0, freshly reset */
static int enumerate(hc_t *h,int ls,unsigned depth)
{
    uint8_t cfg[512]; unsigned mps=8,vid=0,pid=0; int r=-1;
    if(depth>4)return 0x60;
    for(unsigned k=0;k<3 && r<8;k++){ r=control(h,0,ls,8,0x80,6,0x100,0,8); if(r<8)ms(50); }
    if(r<8)return r<0&&r>-16?0x10-r:0x1f;
    mps=pb(h,DBUF+7); if(mps!=8&&mps!=16&&mps!=32&&mps!=64)mps=8;
    const unsigned dclass=pb(h,DBUF+4),addr=h->x?h->cur:h->nextaddr++;
    if(h->x){ if(mps!=8u)xhc_mps0(addr,mps); }                     /* already addressed by the controller */
    else if(control(h,0,ls,mps,0,5,(uint16_t)addr,0,0)<0)return 0x20;
    ms(10);
    if(control(h,addr,ls,mps,0x80,6,0x100,0,18)>=12){ vid=pb(h,DBUF+8)|(unsigned)pb(h,DBUF+9)<<8; pid=pb(h,DBUF+10)|(unsigned)pb(h,DBUF+11)<<8; }
    if(control(h,addr,ls,mps,0x80,6,0x200,0,9)<9)return 0x30;
    unsigned tot=pb(h,DBUF+2)|(unsigned)pb(h,DBUF+3)<<8; if(tot>sizeof(cfg))tot=sizeof(cfg);
    r=control(h,addr,ls,mps,0x80,6,0x200,0,(uint16_t)tot); if(r<9)return 0x31;
    tot=(unsigned)r<tot?(unsigned)r:tot; for(unsigned i=0;i<tot;i++)cfg[i]=pb(h,DBUF+i);
    if(control(h,addr,ls,mps,0,9,cfg[5],0,0)<0)return 0x40;
    ms(10);
    const unsigned me=nseen<5u?nseen++:4u; int first=1;
    seen[me].vid=(uint16_t)vid; seen[me].pid=(uint16_t)pid; seen[me].cls=(uint8_t)dclass; seen[me].sub=seen[me].proto=seen[me].as=0;
    unsigned kind=0,ifn=0,hubep=0,hubmps=1,found=0,ptype=0,rdlen=0,outep=0,omps=0; ep_t *cur=0;
    for(unsigned i=0;i+1<tot && cfg[i]>=2;i+=cfg[i]){
        const uint8_t *d=cfg+i; if(i+d[0]>tot)break;
        if(d[1]==4 && d[0]>=9){
            if(first){ seen[me].cls=d[5]; seen[me].sub=d[6]; seen[me].proto=d[7]; first=0; }
            kind=0; ifn=d[2]; ptype=0; rdlen=0; outep=0; cur=0;
            if(d[3])continue;                      /* alternate settings are not used */
            if(d[3]==0 && d[5]==3 && d[6]==1 && d[7]==1)kind=K_KBD;
            else if(d[3]==0 && d[5]==3 && d[6]==1 && d[7]==2)kind=K_MOUSE;
            else if(d[5]==9)kind=K_HUB;
            else if(d[5]==3)kind=K_HIDX;
            else if((ptype=(unsigned)h6_pad_vendor_kind(vid,ifn,d[5],d[6],d[7]))!=0)kind=K_PAD;
        }else if(d[1]==0x21 && d[0]>=9)rdlen=d[7]|(unsigned)d[8]<<8;
        else if(d[1]==5 && d[0]>=7 && !(d[2]&0x80) && (d[3]&3)==3 && (ptype||kind==K_HIDX||kind==K_MOUSE)){
            outep=d[2]&15u; omps=(d[4]|(unsigned)d[5]<<8)&0x7ffu; if(omps>64u)omps=64u;
            if(cur){ cur->out=(uint8_t)outep; cur->omps=(uint8_t)omps; }
        }else if(d[1]==5 && d[0]>=7 && kind && (d[2]&0x80) && (d[3]&3)==3){
            const unsigned m=(d[4]|(unsigned)d[5]<<8)&0x7ff; ep_ival=d[6];
            if(kind==K_HUB){ hubep=d[2]&15; hubmps=m; }
            else if(kind==K_PAD||kind==K_HIDX||kind==K_MOUSE){
                uint8_t rd[1024]; int slot,n=0; const int hid=kind!=K_PAD,mouse=kind==K_MOUSE;
                if(hid){
                    ptype=(unsigned)h6_pad_hid_kind(vid,pid); if(!ptype)ptype=PAD_HID;
                    if(rdlen>sizeof(rd))rdlen=sizeof(rd);
                    if(rdlen)n=control(h,addr,ls,mps,0x81,6,0x2200,(uint16_t)ifn,(uint16_t)rdlen);
                    for(int k=0;k<n;k++)rd[k]=pb(h,DBUF+(unsigned)k);
                }
                slot=h->nep<MAXEP?h6_pad_add((unsigned)(h-hc),addr,ifn,(int)ptype,rd,n>0?(unsigned)n:0u):-1;
                if(slot>=0){
                    if(mouse)control(h,addr,ls,mps,0x21,11,1,(uint16_t)ifn,0);    /* pad and mouse share it: full reports, not boot */
                    if(hid)control(h,addr,ls,mps,0x21,10,0,(uint16_t)ifn,0);
                    else if(ptype==PAD_X360)control(h,addr,ls,mps,0xc1,1,0x100,(uint16_t)ifn,20); /* clones wait for this */
                    add_ep(h,K_PAD,addr,ls,d[2]&15,m); found=1; seen[me].as=(uint8_t)ptype;
                    cur=&h->ep[h->nep-1u]; cur->pad=(int8_t)slot; cur->ptype=(uint8_t)ptype; cur->out=(uint8_t)outep; cur->omps=(uint8_t)omps;
                }
                else if(mouse){                                          /* an ordinary mouse */
                    control(h,addr,ls,mps,0x21,11,0,(uint16_t)ifn,0);
                    control(h,addr,ls,mps,0x21,10,0,(uint16_t)ifn,0);
                    add_ep(h,K_MOUSE,addr,ls,d[2]&15,m); found=1;
                }
                if(hid && slot<0)ptype=0;
            }
            else{
                control(h,addr,ls,mps,0x21,11,0,(uint16_t)ifn,0);   /* SET_PROTOCOL boot */
                control(h,addr,ls,mps,0x21,10,0,(uint16_t)ifn,0);   /* SET_IDLE 0 */
                add_ep(h,kind,addr,ls,d[2]&15,m); found=1;
            }
            kind=0;
        }
    }
    if((hubep||dclass==9) && h->x)return 0x51;                      /* no hubs on the USB 3.0 port */
    if(hubep||dclass==9){
        int e=hub_setup(h,addr,mps,depth); if(e)return e;
        if(hubep)add_ep(h,K_HUB,addr,ls,hubep,hubmps);
        return 0;
    }
    for(unsigned i=0;i<h->nep;i++){                                 /* Xbox One pads start on request */
        static const uint8_t power[5]={5,0x20,0,1,0},ones[5]={5,0x20,1,0x0f,6},led[7]={0x0a,0x20,2,3,0,1,0x14},auth[6]={6,0x20,3,2,1,0};
        ep_t *p=&h->ep[i]; if(p->addr!=addr||p->kind!=K_PAD)continue;
        if(p->ptype==PAD_X360){ static const uint8_t l360[3]={1,3,2}; send_out(h,p,l360,3); }  /* as Linux xpad: player light, some dongles start on it */
        if(p->ptype!=PAD_GIP)continue;
        send_out(h,p,power,5); if(vid==0x045eu&&pid==0x02eau)send_out(h,p,ones,5);
        send_out(h,p,led,7); send_out(h,p,auth,6);
    }
    return found?0:0x70; /* 0x70: works, but no mouse, keyboard or gamepad on it */
}
static void rescan_x(hc_t *h)
{
    h->nep=0; h->err=0; h->rescan=0; h6_pad_clear((unsigned)(h-hc));
    if(xhc_dead() && xhc_start(h->base)){ h->err=0x01; return; }
    xhc_close_all(); xhc_changed();
    for(unsigned p=0;p<xhc_ports();p++){
        const int s=xhc_port_open(p); if(!s)continue;
        if(s<0){ h->err=(uint8_t)(0x20-s); continue; }
        h->cur=(uint8_t)s; const int e=enumerate(h,0,0); if(e)h->err=(uint8_t)e;
    }
}
static void rescan(hc_t *h)
{
    if(h->x){ rescan_x(h); return; }
    rw(h,R_CTL,rr(h,R_CTL)&~0x14u); frames(h,2);                    /* periodic+control lists off */
    for(unsigned k=0;k<32;k++)pw(h,4*k,0);
    wmb();
    h->nep=0; h->nextaddr=1; h->err=0; nseen=0; h->rescan=0; h6_pad_clear((unsigned)(h-hc));
    rw(h,R_CTL,rr(h,R_CTL)|4u);
    for(unsigned p=0;p<h->ndp;p++){
        const unsigned R=R_RHP+4*p;
        rw(h,R,1u<<16);
        if(!(rr(h,R)&1u))continue;
        ms(100); rw(h,R,1u<<16); if(!(rr(h,R)&1u))continue;
        rw(h,R,1u<<4);
        for(unsigned k=0;k<30 && !(rr(h,R)&(1u<<20));k++)ms(5);
        rw(h,R,1u<<20); ms(12);
        const uint32_t s=rr(h,R);
        if(!(s&2u)){ h->err=0x11; continue; }
        int e=enumerate(h,(s>>9)&1,0); if(e)h->err=(uint8_t)e;
        rw(h,R,0x1e0000u);
    }
}
static void hc_reset(hc_t *h)
{
    rw(h,R_IDIS,0x80000000u); rw(h,R_CTL,0); ms(50);
    rw(h,R_CMD,1); for(unsigned k=0;k<100 && (rr(h,R_CMD)&1u);k++)us(10);
    for(unsigned o=0;o<0x2000u;o+=4)pw(h,o,0);
    wmb();
    rw(h,R_HCCA,h->pool); rw(h,R_CHEAD,0); rw(h,R_BHEAD,0);
    rw(h,R_FMI,((rr(h,R_FMI)^0x80000000u)&0x80000000u)|(0x2778u<<16)|0x2edfu);
    rw(h,R_PST,0x2a2fu);
    rw(h,R_CTL,(2u<<6)|3u);                                     /* operational */
    h->ndp=(uint8_t)(rr(h,R_RHA)&15u); if(h->ndp>4)h->ndp=4;
    rw(h,R_RHS,1u<<16);
    for(unsigned p=0;p<h->ndp;p++)rw(h,R_RHP+4*p,1u<<8);
    ms(150);
}
static void start_hc(uintptr_t base,char name)
{
    hc_t *h=&hc[nhc]; memset(h,0,sizeof(*h)); h->base=base; h->pool=pool_pa+0x2000u*nhc;
    if((rr(h,0)&0xffu)!=0x10u)return;
    pname[nhc]=name; nhc++;
    hc_reset(h); rescan(h);
}
static void start_x(uintptr_t base,char name)
{
    hc_t *h=&hc[nhc]; memset(h,0,sizeof(*h)); h->base=base; h->pool=pool_pa+0x2000u*nhc; h->x=1; pname[nhc]=name; nhc++;
    if(xhc_start(base)){ h->x=2; h->err=0x02; return; }             /* shown as E02, never polled */
    rescan_x(h);
}
static void setb(uintptr_t a,uint32_t clr,uint32_t set){ wr32le(a,(rd32le(a)&~clr)|set); __asm__ volatile("dsb sy"); }
void h6_usb_prepare(void)
{
    uint8_t *m=(uint8_t*)tlsf_malloc_aligned(tlsf,POOL_SZ,4096u); if(!m)return;
    memset(m,0,POOL_SZ); arm_flush_cache((uintptr_t)m,POOL_SZ);
    pool_pa=(uint32_t)mmu_virt2phys((uintptr_t)m);
    mmu_map(pool_pa,POOL_VA,POOL_SZ,MMU_ACCESS|MMU_NS|MMU_ATTR_UNCACHED,0);
    xhc_prepare();
    mmu_map(0x05100000UL,0x05100000UL,0x2000UL,MMU_ACCESS|MMU_NS|MMU_ATTR_DEVICE,0);
    mmu_map(0x05311000UL,0x05311000UL,0x1000UL,MMU_ACCESS|MMU_NS|MMU_ATTR_DEVICE,0);
    const uint32_t extra=h6_ohci_extra;
    if(extra!=0x4f484349u)mmu_map(extra&~4095u,extra&~4095u,0x10000UL,MMU_ACCESS|MMU_NS|MMU_ATTR_DEVICE,0);
}
void h6_usb_start(void)
{
    const uint32_t extra=h6_ohci_extra;
    if(!pool_pa)return;
    if(extra!=0x4f484349u){ if((rd32le(extra)&0xffu)==0x10u)start_hc(extra,'Q'); else start_x(extra,'X'); return; }
    const uintptr_t C=0x03001000UL;
    /* assert controller resets, then clocks on, PHY + bus resets released */
    setb(C+0xa8c,(0x99u<<16),0); us(20);
    setb(C+0xa70,3u<<24,(1u<<31)|(1u<<29)); setb(C+0xa7c,3u<<24,(1u<<31)|(1u<<29));
    setb(C+0xa70,1u<<30,0); setb(C+0xa7c,1u<<30,0); us(50);
    setb(C+0xa70,0,1u<<30); setb(C+0xa7c,0,1u<<30); us(100);
    setb(C+0xa8c,0,0x199u); setb(C+0xa8c,0,0x199u<<16); /* incl. OTG window that holds the PHY regs */ us(100);
    /* PHY0: out of SIDDQ, routed to the host controllers, ID low / VBUS valid */
    setb(0x05100410UL,1u<<3,1u<<5);
    setb(0x05100400UL,(15u<<12)|0x70u,(3u<<16)|(2u<<14)|(3u<<12));
    setb(0x05100420UL,1u,0);
    /* PMU passby for both host ports */
    setb(0x05101800UL,0,0x701u); setb(0x05311800UL,0,0x701u); ms(10);
    /* EHCI: halted, CONFIGFLAG=0 -> ports owned by OHCI */
    for(unsigned i=0;i<2;i++){
        const uintptr_t e=i?0x05311000UL:0x05101000UL; const unsigned cl=rd32le(e)&0xffu;
        if(cl>=0x10 && cl<=0x40){ setb(e+cl,1u,0); wr32le(e+cl+0x40,0); }
    }
    ms(5);
    start_hc(0x05101400UL,'0'); start_hc(0x05311400UL,'3');
    if(!xhc_h6_power())start_x(0x05200000UL,'X');                   /* blue port */
}

/* ---- input side ---- */
/* producer = USB core, consumer = chipset core */
static int mx,my; static uint8_t mbtn; static unsigned mnew;
unsigned h6_usb_reports;
static uint8_t kq[64]; static unsigned kh,kt;
static void kput(uint8_t c)
{
    const unsigned h=kh; if(((h+1)&63u)==__atomic_load_n(&kt,__ATOMIC_ACQUIRE))return;
    kq[h]=c; __atomic_store_n(&kh,(h+1)&63u,__ATOMIC_RELEASE);
}
/* HID usage -> Amiga raw key; 0 = unmapped, 0x7f stands for raw key 0 (backquote) */
static const uint8_t kmap[0x65]={
 [0x04]=0x20,0x35,0x33,0x22,0x12,0x23,0x24,0x25,0x17,0x26,0x27,0x28,0x37,0x36,0x18,0x19,0x10,0x13,0x21,0x14,0x16,0x34,0x11,0x32,0x15,0x31,
 [0x1e]=0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,
 [0x28]=0x44,0x45,0x41,0x42,0x40,0x0b,0x0c,0x1a,0x1b,0x0d,0x2b,0x29,0x2a,0x7f,0x38,0x39,0x3a,0x62,
 [0x3a]=0x50,0x51,0x52,0x53,0x54,0x55,0x56,0x57,0x58,0x59,
 [0x49]=0x5f,[0x4c]=0x46,[0x4f]=0x4e,0x4f,0x4d,0x4c,
 [0x54]=0x5c,0x5d,0x4a,0x5e,0x43,0x1d,0x1e,0x1f,0x2d,0x2e,0x2f,0x3d,0x3e,0x3f,0x0f,0x3c,0x30 };
static const uint8_t mmap8[8]={0x63,0x60,0x64,0x66,0x63,0x61,0x65,0x67};
/* LCtrl+LAlt+F12 display menu, LCtrl+LShift+F11 ARM reboot (as on the Pi 5), LCtrl+LShift+F10 or
 * Ctrl+Amiga+Amiga Amiga reboot. While the menu is open no key press reaches the Amiga. */
extern void h6_osd_control(unsigned); extern int h6_osd_visible(void);
extern void h6_arm_reboot(void),h6_amiga_reboot(void);
static uint8_t mods,sent[0x65];
static void key(uint8_t u,int down)
{
    static int caps; if(u>0x64)return;
    if(down){
        if(u==0x45 && (mods&0x05u)==0x05u){ h6_osd_control(1); return; }
        if(u==0x44 && (mods&0x03u)==0x03u){ h6_arm_reboot(); return; }
        if(u==0x43 && (mods&0x03u)==0x03u){ h6_amiga_reboot(); return; }
        if(h6_osd_visible()){
            const unsigned c=u==0x52?2u:u==0x51?3u:u==0x50?4u:u==0x4f?5u:(u==0x28||u==0x58)?6u:u==0x29?7u:0u;
            if(c)h6_osd_control(c);
            return;
        }
        sent[u]=1;
    }else{ if(!sent[u])return; sent[u]=0; }
    if(!kmap[u])return;
    if(kmap[u]==0x62){ if(down){ caps=!caps; kput(caps?0x62:0xe2); } return; }
    kput((kmap[u]==0x7f?0:kmap[u])|(down?0:0x80));
}
static void kbd(ep_t *p,const uint8_t *r)
{
    if(r[2]==1)return; /* rollover */
    mods=r[0];
    #define AAA(m) (((m)&0x11u) && ((m)&0x88u)==0x88u)
    if(AAA(r[0]) && !AAA(p->last[0]))h6_amiga_reboot();
    for(unsigned b=0;b<8;b++)if((r[0]^p->last[0])&(1u<<b))kput(mmap8[b]|((r[0]>>b)&1?0:0x80));
    for(unsigned i=2;i<8;i++){
        unsigned a=0,b=0;
        for(unsigned k=2;k<8;k++){ if(p->last[i]==r[k])a=1; if(r[i]==p->last[k])b=1; }
        if(p->last[i]>3 && !a)key(p->last[i],0);
        if(r[i]>3 && !b)key(r[i],1);
    }
    memcpy(p->last,r,8);
}
static void got_report(hc_t *h,ep_t *p,uint8_t *r,unsigned n)
{
    h6_usb_reports++;
    if(p->kind==K_MOUSE && n>=3){ __atomic_store_n(&mbtn,r[0]&7u,__ATOMIC_RELAXED); __atomic_fetch_add(&mx,(int8_t)r[1],__ATOMIC_RELAXED); __atomic_fetch_add(&my,(int8_t)r[2],__ATOMIC_RELAXED); __atomic_store_n(&mnew,1u,__ATOMIC_RELEASE); }
    else if(p->kind==K_KBD && n>=8)kbd(p,r);
    else if(p->kind==K_PAD && p->ptype==PAD_SHANWAN && r[0]==5u && n>=4u){ /* DYONDER mouse half */
        __atomic_store_n(&mbtn,r[1]&7u,__ATOMIC_RELAXED); __atomic_fetch_add(&mx,(int8_t)r[2],__ATOMIC_RELAXED); __atomic_fetch_add(&my,(int8_t)r[3],__ATOMIC_RELAXED); __atomic_store_n(&mnew,1u,__ATOMIC_RELEASE);
    }
    else if(p->kind==K_PAD){ padlen=n; padcount++; memcpy(padraw,r,16); if(h6_pad_report(p->pad,r,n))p->led=1; }
    else if(p->kind==K_HUB){
        for(unsigned q=1;q<8;q++)if(r[0]&(1u<<q)){
            if(control(h,p->addr,0,8,0xa3,0,0,(uint16_t)q,4)==4 && (pb(h,DBUF+2)&1))h->rescan=1;
            else for(unsigned f=17;f<=20;f++)control(h,p->addr,0,8,0x23,1,(uint16_t)f,(uint16_t)q,0);
        }
    }
}
void h6_usb_poll(void)
{
    for(unsigned c=0;c<nhc;c++){
        hc_t *h=&hc[c];
        if(h->x>1u)continue;
        if(h->x){
            if(xhc_dead()){ h->rescan=1; }
            else if(xhc_changed()){ h->rescan=1; h->tries=0; }
            for(unsigned i=0;i<h->nep;i++){ uint8_t r[64]={0}; const int n=xhc_in(h->ep[i].xi,r,64u); if(n>0)got_report(h,&h->ep[i],r,(unsigned)n); }
        }else{
        if(rr(h,R_IST)&0x10u){ hc_reset(h); h->rescan=1; }        /* unrecoverable error */
        rw(h,R_IST,2u);                                          /* let the done queue drain */
        for(unsigned p=0;p<h->ndp;p++)if(rr(h,R_RHP+4*p)&(1u<<16)){ h->rescan=1; h->tries=0; }
        for(unsigned i=0;i<h->nep;i++){
            ep_t *p=&h->ep[i]; const unsigned a=p->cur,b=a^1u;
            const uint32_t cc=pr(h,TDI(i,a))>>28,hd=pr(h,EDI(i)+8);
            if(cc>=14 || (!(hd&1u) && (hd&~15u)!=h->pool+TDI(i,b)))continue;
            uint8_t r[64]={0}; unsigned n=0;
            if(!cc){
                const uint32_t cbp=pr(h,TDI(i,a)+4); n=cbp?cbp-(h->pool+IBUF(i)):p->len;
                for(unsigned k=0;k<n && k<64;k++)r[k]=pb(h,IBUF(i)+k);
            }
            /* old dummy becomes the live TD, old TD becomes the dummy */
            td(h,TDI(i,b),(2u<<19)|(1u<<18),IBUF(i),p->len,TDI(i,a)); wmb();
            if(hd&1u)pw(h,EDI(i)+8,(h->pool+TDI(i,b))|(cc==4?0:hd&2u)); /* clear halt */
            pw(h,EDI(i)+4,h->pool+TDI(i,a)); wmb(); p->cur=(uint8_t)b;
            if(cc||!n)continue;
            got_report(h,p,r,n);
        }
        }
        for(unsigned i=0;i<h->nep;i++){                             /* wireless receiver: light, and "who is there" */
            ep_t *p=&h->ep[i]; if(p->kind!=K_PAD||!p->out)continue;
            if(p->ptype==PAD_SWITCH && p->step<5u && now()>=p->ask){   /* Pi 4 R96 start sequence, one packet at a time so the replies are read */
                static const uint8_t c[5][12]={{0x80,2},{0x80,3},{0x80,2},{0x80,4},{1,0,0,1,0x40,0x40,0,1,0x40,0x40,3,0x30}};
                uint8_t o[64]={0}; memcpy(o,c[p->step],12); send_out(h,p,o,64); p->step++; p->ask=now()+freq()/12u;
            }
            if(p->ptype!=PAD_X360W)continue;
            if(p->led){ const uint8_t l[12]={0,0,8,(uint8_t)(0x46u+(unsigned)p->pad%4u)}; send_out(h,p,l,12); p->led=0; }
            else if(now()>=p->ask){ static const uint8_t q[12]={8,0,0x0f,0xc0}; send_out(h,p,q,12); p->ask=now()+freq()*2u; }
        }
        /* a device that failed to answer gets more chances (slow receivers, bad contact) */
        if(h->err && h->err!=0x70 && h->tries<10 && now()>=h->retry_at){ h->tries++; h->rescan=1; }
        if(h->rescan){ rescan(h); h->retry_at=now()+freq()*3u; __atomic_store_n(&mbtn,0,__ATOMIC_RELAXED); __atomic_store_n(&mnew,1u,__ATOMIC_RELEASE); }
    }
}
/* One boot report per Amiga frame: counters are 8 bit, so motion is bounded per frame. */
static int take(int *v)
{
    int c=__atomic_load_n(v,__ATOMIC_RELAXED),x=c/2; x=x>100?100:x<-100?-100:x;
    int left=c-x*2; left=left>400?400:left<-400?-400:left;
    __atomic_fetch_sub(v,c-left,__ATOMIC_RELAXED); return x;
}
int h6_usb_mouse(uint8_t rep[4])
{
    const unsigned n=__atomic_exchange_n(&mnew,0u,__ATOMIC_ACQUIRE); const int x=take(&mx),y=take(&my);
    if(!n && !x && !y)return 0;
    rep[0]=__atomic_load_n(&mbtn,__ATOMIC_RELAXED); rep[1]=(uint8_t)x; rep[2]=(uint8_t)y; rep[3]=0; return 1;
}
int h6_usb_key_peek(void){ return __atomic_load_n(&kh,__ATOMIC_ACQUIRE)==kt?-1:kq[kt]; }
void h6_usb_key_drop(void){ __atomic_store_n(&kt,(kt+1)&63u,__ATOMIC_RELEASE); }
/* "P0:MOUSE P3:KBD+MOUSE" / "P0:NONE" / "P0:E31" */
void h6_usb_status(char *o,unsigned n)
{
    static const char *nm[]={"","KBD","MOUSE","HUB","PAD"}; unsigned l=0;
#define PUT(ch) do{ if(l+1<n)o[l++]=(ch); }while(0)
    if(!nhc){ const char *s="NO CONTROLLER"; while(*s)PUT(*s++); }
    for(unsigned c=0;c<nhc;c++){
        if(c)PUT(' ');
        PUT('P'); PUT(pname[c]); PUT(':');
        for(unsigned i=0;i<hc[c].nep;i++){ if(i)PUT('+'); for(const char *s=nm[hc[c].ep[i].kind];*s;)PUT(*s++); }
        if(hc[c].err){ PUT('E'); PUT("0123456789ABCDEF"[hc[c].err>>4]); PUT("0123456789ABCDEF"[hc[c].err&15]); }
        else if(!hc[c].nep){ const char *s="EMPTY"; while(*s)PUT(*s++); }
    }
    o[l]=0;
}
/* screen lines 0-4: devices, 5-6: last pad packet, 7: joystick port as the Amiga sees it */
void h6_usb_diag(unsigned n,char *o)
{
    static const char *as[]={"-","HID","SWAN","X360","X36W","XONE","220D","SWCH"}; unsigned l=0;
#define HX(v,d) do{ for(int k_=(d)*4-4;k_>=0;k_-=4)o[l++]="0123456789ABCDEF"[((v)>>k_)&15u]; }while(0)
    if(n<5u){ if(n<nseen){ HX(seen[n].vid,4); o[l++]=':'; HX(seen[n].pid,4); o[l++]=' '; HX(seen[n].cls,2); HX(seen[n].sub,2); HX(seen[n].proto,2); o[l++]=' '; for(const char *s=as[seen[n].as<8u?seen[n].as:0];*s;)o[l++]=*s++; } }
    else if(n<7u){ o[l++]=n==5u?'R':' '; o[l++]=' '; for(unsigned i=0;i<8u;i++)HX(padraw[(n-5u)*8u+i],2); }
    else{ o[l++]='J'; o[l++]=' '; HX(h6_pad_port[1],5); o[l++]=' '; HX(padlen,2); o[l++]=' '; HX(padcount,4); }
    o[l]=0;
}
