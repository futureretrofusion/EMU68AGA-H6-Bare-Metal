/* SPDX-License-Identifier: GPL-2.0-or-later
 * Amiga hard disk on the SD card: MBR type 0x76 partition with an RDB, presented to the 68k
 * by the ROM module in rom/h6sd.s. The card is only ever read. Sectors the Amiga writes are
 * held in RAM and returned on later reads until power-off. */
#include <stdint.h>
#include "support.h"
#include "config.h"
#include "mmu.h"
#include "globals.h"
#include "tlsf.h"
#include "h6_hdd.h"
#include "h6_mmc.h"
#include "rom/h6sd_rom.h"
#define ROM_GA 0x00f00000u
#define ROM_SZ 0x80000u
#include "h6_rtg.h"
#include "h6_dt.h"
#define KVA(pa) ((void*)(0xffffff9000000000ULL+(pa)))
#define HELD_PA 0x5B000000UL               /* 0x58000000: RTG board memory, see h6_rtg.c */
extern int h6_ram_span_contains(uint64_t start,uint64_t end);
int h6_hdd_state; uint32_t h6_hdd_reads,h6_hdd_errors,h6_hdd_held;

#ifdef H6_TEST_VIRTIO
#include "h6_test_virtio.h"
#else
#define card_init h6_mmc_init
#define card_read h6_mmc_read
#endif

/* ---- held writes: 4 KiB clusters with a per-sector valid mask ---- */
#define HASH 16384u
static uint32_t held_max; static uint8_t *held_mem;
static struct held { uint32_t key,next; uint32_t mask; } *held; static uint32_t *hhead;
static struct held *hfind(uint32_t c){ for(uint32_t i=hhead[(c^(c>>14))%HASH];i;i=held[i].next)if(held[i].key==c)return &held[i]; return 0; }
static uint32_t base_lba,capacity,card_sectors;
/* The Raspberry Pi RTG board does not exist here and its driver ends the startup script with
 * an error. Scripts shared with a Pi test for it with IF EXISTS; answer that test with a name
 * that is not there. Applied to the copy in RAM only, never to the card. */
static void no_pi_rtg(uint8_t *d,unsigned len)
{
    static const char t[]="EXISTS DEVS:Monitors/emu68-VideoCore"; const unsigned L=sizeof(t)-1;
    for(unsigned i=27;i+9u<=len;i++){
        if(d[i]!='V'||d[i-1]!='-'||d[i-2]!='8')continue;       /* ...emu68-V */
        const unsigned b=i-27u; unsigned k=0;
        if(b+L>len)break;
        while(k<L && d[b+k]==(uint8_t)t[k])k++;
        if(k==L)memcpy(d+b+21,"h6-no-RTG-board",15);
    }
}
/* S:WHDLoad-Wrapper/Updater/WHDUpdate.conf: the wrapper looks for updates on the internet before
 * every game. There is no network on the H6, so the setting reads as 1 here. The card is unchanged. */
static void no_whd_update(uint8_t *d,unsigned len)
{
    static const char t[]="DisableOnlineChecks=0"; const unsigned L=sizeof(t)-1;
    for(unsigned i=0;i+L+1u<=len;i++){
        if(d[i]!='D'||d[i+7u]!='O'||d[i+20u]!='0'||d[i+21u]!='\n')continue;
        unsigned k=0; while(k<L && d[i+k]==(uint8_t)t[k])k++;
        if(k==L)d[i+20u]='1';
    }
}
/* wifipi.device drives the Raspberry Pi's Wi-Fi chip. Here its tasks never answer, and its Expunge then
 * waits for them forever: WHDLoad flushes memory when it starts, which runs that Expunge (R57 to R63 stall).
 * Without its resident tag the file does not load as a device, as on a machine without the driver. */
static void no_pi_wifi(uint8_t *d,unsigned len)
{
    static const char t[]="wifipi.device";
    for(unsigned i=0;i+26u+sizeof(t)<=len;i+=2u){
        if(d[i]!=0x4au||d[i+1u]!=0xfcu||d[i+26u]!='w')continue;
        unsigned k=0; while(k<sizeof(t)-1u && d[i+26u+k]==(uint8_t)t[k])k++;
        if(k==sizeof(t)-1u){ d[i]=0x4eu; d[i+1u]=0x71u; }
    }
}
static int hd_read(uint32_t lba,unsigned n,uint8_t *dst) /* card sector numbers */
{
    if(card_read(lba,n,dst)){ h6_hdd_errors++; return -1; }
    h6_hdd_reads+=n; if(!h6_rtg_present)no_pi_rtg(dst,n*512u); no_whd_update(dst,n*512u); no_pi_wifi(dst,n*512u);
    if(h6_hdd_held)for(unsigned i=0;i<n;i++){
        const uint32_t s=lba+i; struct held *h=hfind(s>>3);
        if(!h){ i+=7u-(s&7u); continue; }
        if(h->mask&(1u<<(s&7u)))memcpy(dst+512u*i,held_mem+4096u*(uint32_t)(h-held)+512u*(s&7u),512);
    }
    return 0;
}
static int hd_hold(uint32_t lba,unsigned n,const uint8_t *src)
{
    for(unsigned i=0;i<n;i++){
        const uint32_t s=lba+i,c=s>>3; struct held *h=hfind(c);
        if(!h){
            if(h6_hdd_held+1u>=held_max)return -1;
            const uint32_t k=++h6_hdd_held,b=(c^(c>>14))%HASH; h=&held[k]; h->key=c; h->mask=0; h->next=hhead[b]; hhead[b]=k;
        }
        memcpy(held_mem+4096u*(uint32_t)(h-held)+512u*(s&7u),src+512u*i,512); h->mask|=1u<<(s&7u);
    }
    return 0;
}

/* ---- 68k request handling ---- */
static volatile uint32_t state;                    /* 0 done, 1 busy, 2 done without reply */
static struct { uint32_t lba,left,done; uint8_t *p; uint8_t *io; int wr; } rq;
static uint8_t *rom; static uint8_t *fsbuf; static uint32_t fsbytes,fsneed,fsseg;
static uint32_t g32(const uint8_t *p){ return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3]; }
static void s32(uint8_t *p,uint32_t v){ p[0]=(uint8_t)(v>>24);p[1]=(uint8_t)(v>>16);p[2]=(uint8_t)(v>>8);p[3]=(uint8_t)v; }
static void done(uint8_t *io,int err,uint32_t actual,uint32_t st)
{
    io[31]=(uint8_t)err; s32(io+32,actual); __atomic_store_n(&state,st,__ATOMIC_RELEASE);
}
int h6_hdd_busy(void){ return __atomic_load_n(&state,__ATOMIC_ACQUIRE)==1u && rq.io; }
void h6_hdd_service(void)
{
    if(!h6_hdd_busy())return;
    const unsigned n=rq.left>128u?128u:rq.left;
    if(rq.wr?hd_hold(rq.lba,n,rq.p):hd_read(rq.lba,n,rq.p)){ uint8_t *io=rq.io; rq.io=0; done(io,rq.wr?28:20,rq.done,0); return; }
    rq.lba+=n; rq.p+=512u*n; rq.left-=n; rq.done+=512u*n;
    if(!rq.left){ uint8_t *io=rq.io; rq.io=0; done(io,0,rq.done,0); }
}
static void submit(uint32_t ga)
{
    static const uint16_t cmds[]={2,3,4,5,9,10,11,13,14,15,18,19,20,21,22,24,25,26,27,0x4000,0xc000,0xc001,0xc002,0xc003,0};
    uint8_t *io=(uint8_t*)h6_guest_ptr(ga,48); state=1;
    if(!io){ state=0; return; }
    const unsigned cmd=(unsigned)io[28]<<8|io[29]; const uint32_t hi=g32(io+32),len=g32(io+36),data=g32(io+40),lo=g32(io+44);
    const uint8_t *u=(const uint8_t*)h6_guest_ptr(g32(io+24),40); const int whole=u && g32(u+36)==1;
    const uint32_t base=whole?0:base_lba,cap=whole?card_sectors:capacity;
    const int is64=(cmd>=24&&cmd<=27)||cmd>=0xc000;
    switch(cmd){
    case 2: case 24: case 0xc000: case 3: case 11: case 25: case 27: case 0xc001: case 0xc003: {
        const uint64_t off=(is64?(uint64_t)hi<<32:0)|lo; uint8_t *p=len?(uint8_t*)h6_guest_ptr(data,len):rom;
        if((off|len)&511u){ done(io,-4,0,0); return; }
        if(!p){ done(io,-5,0,0); return; }
        if((off>>9)+(len>>9)>cap){ done(io,-5,0,0); return; }
        if(!len){ done(io,0,0,0); return; }
        rq.lba=base+(uint32_t)(off>>9); rq.left=len>>9; rq.done=0; rq.p=p; rq.wr=!(cmd==2||cmd==24||cmd==0xc000);
        __atomic_store_n(&rq.io,io,__ATOMIC_RELEASE); __asm__ volatile("dsb ish; sev"); return; }
    case 13: done(io,0,1,0); return;                         /* CHANGENUM */
    case 18: done(io,0,1,0); return;                         /* GETDRIVETYPE: nothing special */
    case 4: case 5: case 9: case 10: case 14: case 15: case 19: case 21: case 26: case 0xc002: done(io,0,0,0); return;
    case 20: done(io,0,0,2); return;                         /* ADDCHANGEINT stays queued */
    case 22: {                                               /* GETGEOMETRY */
        uint8_t *g=(uint8_t*)h6_guest_ptr(data,32); if(!g){ done(io,-5,0,0); return; }
        s32(g,512); s32(g+4,cap); s32(g+8,cap/1008u); s32(g+12,1008); s32(g+16,16); s32(g+20,63); s32(g+24,1); s32(g+28,0);
        done(io,0,32,0); return; }
    case 0x4000: {                                           /* NSCMD_DEVICEQUERY */
        uint8_t *q=(uint8_t*)h6_guest_ptr(data,16); if(!q||len<16){ done(io,-4,0,0); return; }
        for(unsigned i=0;i<sizeof(cmds)/2;i++){ rom[0x7000+2*i]=(uint8_t)(cmds[i]>>8); rom[0x7001+2*i]=(uint8_t)cmds[i]; }
        s32(q,0); s32(q+4,16); q[8]=0;q[9]=5;q[10]=q[11]=0; s32(q+12,ROM_GA+0x7000u); done(io,0,16,0); return; }
    default: done(io,-3,0,0); return;
    }
}

/* ---- file system from the RDB: AmigaDOS hunk file -> seglist in 68k memory ---- */
static int hunks(uint32_t ga)
{
    const uint8_t *f=fsbuf,*e=fsbuf+fsbytes; static uint32_t at[64],sz[64];
    if(fsbytes<32||g32(f)!=0x3f3||g32(f+4))return 0;
    const uint32_t first=g32(f+12),last=g32(f+16); if(last<first||last-first>=64)return 0;
    const unsigned n=last-first+1; f+=20; uint32_t o=0;
    for(unsigned i=0;i<n;i++){ const uint32_t w=g32(f); f+=4; if((w>>30)==3)f+=4; sz[i]=(w&0x3fffffffu)*4u; at[i]=o; o+=(8u+sz[i]+7u)&~7u; }
    if(!ga){ fsneed=o; return 1; }
    uint8_t *m=(uint8_t*)h6_guest_ptr(ga,o); if(!m)return 0;
    memset(m,0,o);
    for(unsigned i=0;i<n;i++){ s32(m+at[i],sz[i]+8u); s32(m+at[i]+4,i+1<n?(ga+at[i+1]+4u)>>2:0); }
    unsigned h=0;
    while(f+4<=e && h<n){
        const uint32_t t=g32(f)&0x3fffffffu; f+=4; uint8_t *d=m+at[h]+8;
        if(t==0x3e9||t==0x3ea){ const uint32_t l=g32(f)*4u; if(l>sz[h]||f+4+l>e)return 0; memcpy(d,f+4,l); f+=4+l; }
        else if(t==0x3eb)f+=4;
        else if(t==0x3ec){ uint32_t c; while((c=g32(f))){ const uint32_t r=g32(f+4); f+=8; if(r>=n)return 0; while(c--){ const uint32_t x=g32(f); f+=4; if(x+4>sz[h])return 0; s32(d+x,g32(d+x)+ga+at[r]+8u); } } f+=4; }
        else if(t==0x3f7||t==0x3fc){ const uint8_t *b=f; uint32_t c; while((c=(uint32_t)f[0]<<8|f[1])){ const uint32_t r=(uint32_t)f[2]<<8|f[3]; f+=4; if(r>=n)return 0; while(c--){ const uint32_t x=(uint32_t)f[0]<<8|f[1]; f+=2; if(x+4>sz[h])return 0; s32(d+x,g32(d+x)+ga+at[r]+8u); } } f+=2; if((f-b)&2)f+=2; }
        else if(t==0x3f0){ uint32_t c; while((c=g32(f)&0xffffffu))f+=8+4*c; f+=4; }
        else if(t==0x3f1)f+=4+4*g32(f);
        else if(t==0x3f2)h++;
        else return 0;
    }
    return h==n;
}
int h6_hdd_mmio(unsigned a,int n,uint64_t *v,int wr)
{
    if(h6_hdd_state!=1||n!=4)return 0;
    const unsigned r=a&0xffffu;
    if(wr){ if(r==4)submit((uint32_t)*v); else if(r==16)fsseg=hunks((uint32_t)*v)?((uint32_t)*v+4u)>>2:0; return 1; }
    *v=r==0?0x48364844u:r==8?__atomic_load_n(&state,__ATOMIC_ACQUIRE):r==12?fsneed:r==20?fsseg:0xffffffffu; return 1;
}
static int block(uint32_t b,uint8_t *q,uint32_t id){ return b>=capacity||hd_read(base_lba+b,1,q)||g32(q)!=id?-1:0; }
void h6_hdd_init(void)
{
    static uint8_t q[512] __attribute__((aligned(64))),l[512] __attribute__((aligned(64)));
    mmu_map(0x04020000UL,0x04020000UL,0x1000UL,MMU_ACCESS|MMU_NS|MMU_ATTR_DEVICE,0);
    if(card_init()){ h6_hdd_state=-1; return; }
    if(card_read(0,1,q)){ h6_hdd_state=-2; return; }
    for(unsigned i=0;i<4;i++){ const uint8_t *p=q+446+16*i; const uint32_t en=(p[8]|(uint32_t)p[9]<<8|(uint32_t)p[10]<<16|(uint32_t)p[11]<<24)+(p[12]|(uint32_t)p[13]<<8|(uint32_t)p[14]<<16|(uint32_t)p[15]<<24);
        if(en>card_sectors)card_sectors=en;
        if(p[4]==0x76 && !capacity){ base_lba=p[8]|(uint32_t)p[9]<<8|(uint32_t)p[10]<<16|(uint32_t)p[11]<<24; capacity=p[12]|(uint32_t)p[13]<<8|(uint32_t)p[14]<<16|(uint32_t)p[15]<<24; } }
    if(!capacity){ h6_hdd_state=-3; return; }
    rom=(uint8_t*)tlsf_malloc_aligned(tlsf,ROM_SZ,4096u);
    const uint64_t jit=(uint64_t)(uintptr_t)globals.m68k_jit_phys_base;       /* top of RAM: keep clear of it */
    for(uint64_t mb=512;mb>=32&&!held_max;mb/=2){
        const uint64_t e=HELD_PA+(mb<<20);
        if(h6_ram_span_contains(HELD_PA,e) && (jit<=HELD_PA || e+0x04000000ULL<=jit))held_max=(uint32_t)(mb*256u);
    }
    held=(struct held*)tlsf_malloc(tlsf,sizeof(*held)*(held_max+1u)); hhead=(uint32_t*)tlsf_malloc(tlsf,4u*HASH);
    if(!rom||!held||!hhead){ h6_hdd_state=-4; return; }
    memset(hhead,0,4u*HASH); held_mem=(uint8_t*)KVA(HELD_PA);
    memset(rom,0,ROM_SZ); memcpy(rom,h6sd_rom,sizeof(h6sd_rom)); h6_dt_install(rom+0x10000u,ROM_GA+0x10000u);
    unsigned i=0; for(;i<16;i++)if(!block(i,q,0x5244534bu))break;                  /* RDSK */
    if(i==16){ h6_hdd_state=-5; return; }
    uint32_t part=g32(q+28),fs=g32(q+32),cnt=0,stack=4096,prio=10,gv=0xffffffffu,fstype=0;
    /* newest PFS3 (or, failing that, the first entry) */
    uint32_t best=0,ver=0; for(unsigned k=0;k<16 && fs!=0xffffffffu && !block(fs,q,0x46534844u);k++){ const uint32_t v=g32(q+36); if(!best||v>ver){ best=fs; ver=v; } fs=g32(q+16); }
    if(best && !block(best,q,0x46534844u)){
        const uint32_t pf=g32(q+40); fstype=g32(q+32); uint32_t s=g32(q+72);
        if(pf&0x10u)stack=g32(q+60);
        if(pf&0x20u)prio=g32(q+64);
        if(pf&0x100u)gv=g32(q+76);
        fsbuf=(uint8_t*)tlsf_malloc(tlsf,512u*1024u);
        while(fsbuf && s!=0xffffffffu && fsbytes+492u<=512u*1024u && !block(s,l,0x4c534547u)){ const uint32_t w=g32(l+4)-5u; if(w>123u)break; memcpy(fsbuf+fsbytes,l+20,w*4u); fsbytes+=w*4u; s=g32(l+16); }
        if(!fsbuf||!hunks(0))fsneed=0;
    }
    for(unsigned k=0;k<32 && part!=0xffffffffu && !block(part,q,0x50415254u);k++){      /* PART */
        const uint32_t fl=g32(q+20); uint8_t *r=rom+0x8100u+0x200u*cnt; part=g32(q+16);
        if(fl&2u)continue;                                                            /* not auto-mounted */
        const unsigned nl=q[36]>30?30:q[36]; const uint32_t ts=g32(q+128);
        s32(r,ROM_GA+0x8100u+0x200u*cnt+0xc0u); s32(r+4,ROM_GA+30u); s32(r+8,0); s32(r+12,0);
        memcpy(r+16,q+128,(ts>19u?20u:ts+1u)*4u); if(ts>19u)s32(r+16,19);
        const uint32_t pri=ts>=15?g32(q+128+60):0;
        s32(r+0x80,(fl&1u)?pri:(uint32_t)-128); s32(r+0x84,1);
        s32(r+0x88,fsneed && ts>=16 && (g32(q+128+64)>>8)==(fstype>>8)); s32(r+0x8c,stack<4096u?4096u:stack); s32(r+0x90,prio); s32(r+0x94,gv);
        memcpy(r+0xc0,q+37,nl); cnt++;
    }
    s32(rom+0x8000,cnt);
    if(!cnt){ h6_hdd_state=-6; return; }
    mmu_map(mmu_virt2phys((uintptr_t)rom),ROM_GA,ROM_SZ,MMU_ACCESS|MMU_ISHARE|MMU_ALLOW_EL0|MMU_READ_ONLY|MMU_ATTR_CACHED,0);
    h6_hdd_errors=0; h6_hdd_state=1;
}
