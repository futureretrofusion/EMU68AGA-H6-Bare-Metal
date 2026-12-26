/* SPDX-License-Identifier: GPL-2.0-or-later
 * H6 RTG: the display half of the Picasso96 board in rom/h6rtg.s. The 68k draws straight into cached
 * board memory; the video core compares each row with what it showed last, converts changed rows and
 * scales them to the 1280x720 framebuffer. The pointer is mixed in here, never in board memory. */
#include <stdint.h>
#include <string.h>
#include "support.h"
#include "config.h"
#include "mmu.h"
#include "globals.h"
#include "h6_rtg.h"
#include "h6_screen.h"
#define KVA(pa) (0xffffff9000000000ULL+(pa))
#define FB 0xffffff904b000000ULL
#define FBW 1280u
#define FBH 720u
#define FBP (FBW*4u)
#define MAXW 1920u                   /* widest mode; larger than the screen is scaled down */
#define VRAM_PA 0x58000000UL
#define VRAM_GA 0x60000000UL
#define VRAM_SZ 0x02000000UL
#define VRAM_USE 0x01FF0000UL
#define SHADOW_PA 0x5A000000UL       /* 16 MB: rows as last shown */
#define SHADOW_SZ 0x01000000UL
#define MAXROWS 1200u
struct shared {                      /* big endian on both sides */
    uint32_t magic,enable,addr,width,format,modew,modeh,modef;
    int32_t x,y;
    uint32_t spron; int32_t sprx,spry; uint32_t sprh,sprf,sprseq,sprcol[3],pad,vbl,clutseq;
};
static volatile struct shared *const S=(volatile struct shared*)KVA(VRAM_PA+VRAM_USE);
static volatile uint32_t *const IMAGE=(volatile uint32_t*)KVA(VRAM_PA+VRAM_USE+0x100u);
static volatile uint32_t *const CLUT=(volatile uint32_t*)KVA(VRAM_PA+VRAM_USE+0x800u);
extern int h6_ram_span_contains(uint64_t,uint64_t);
int h6_rtg_present;
struct view { uint32_t addr,width,format,modew,modeh,modef,clutseq; int32_t x,y; };
static struct view cur;
static int was_on;
static uint32_t lut[256];
static uint16_t xi[FBW],xf[FBW],yi[FBH],yf[FBH];
static uint32_t outw,outh,left,top;
static uint8_t changed[MAXROWS+1u];
static uint8_t sprite[48][32]; static uint32_t sprcol[4];
static int32_t sx,sy; static uint32_t sh,sseq; static int son;
static uint32_t src[MAXW] __attribute__((aligned(64))),row[2][FBW] __attribute__((aligned(64)));
static int32_t rowno[2]={-1,-1};

void h6_rtg_init(void)
{
    const uint64_t jit=(uint64_t)(uintptr_t)globals.m68k_jit_phys_base,e=SHADOW_PA+SHADOW_SZ;
    if(!h6_ram_span_contains(VRAM_PA,e) || (jit<e && jit+0x04000000ULL>VRAM_PA))return;
    memset((void*)KVA(VRAM_PA),0,VRAM_SZ);
    S->magic=0x48365643u;
    mmu_map(VRAM_PA,VRAM_GA,VRAM_SZ,MMU_ACCESS|MMU_ISHARE|MMU_ALLOW_EL0|MMU_ATTR_CACHED,0);
    h6_rtg_present=1;
}
void h6_rtg_reset(void){ if(h6_rtg_present){ S->enable=0; S->spron=0; S->addr=0; } }
static uint32_t bytes_of(uint32_t f)
{
    static const uint8_t b[14]={0,1,3,3,2,2,4,4,4,4,2,2,2,2};
    return f<14u?b[f]:0;
}
int h6_rtg_active(void)
{
    if(!h6_rtg_present || !S->enable)return 0;
    return S->addr-VRAM_GA<VRAM_USE && bytes_of(S->format) && S->modew && S->modeh && S->width;
}
/* one row of board memory to framebuffer pixels (bytes B,G,R,X) */
#define EACH(x) for(uint32_t i=0;i<n;i++){ x; } break
static void convert(uint32_t *o,const uint8_t *p,uint32_t n,uint32_t f)
{
    const uint32_t *l=(const uint32_t*)p; const uint16_t *h=(const uint16_t*)p;
#define C565(v,hi,lo) { const uint32_t a=(v)>>11,g=((v)>>5)&63u,c=(v)&31u; o[i]=((c<<3|c>>2)<<lo)|((g<<2|g>>4)<<16)|((a<<3|a>>2)<<hi)|255u; }
#define C555(v,hi,lo) { const uint32_t a=((v)>>10)&31u,g=((v)>>5)&31u,c=(v)&31u; o[i]=((c<<3|c>>2)<<lo)|((g<<3|g>>2)<<16)|((a<<3|a>>2)<<hi)|255u; }
    switch(f){
    case 1: EACH(o[i]=lut[p[i]]);
    case 2: EACH(o[i]=(uint32_t)p[3u*i+2u]<<24|(uint32_t)p[3u*i+1u]<<16|(uint32_t)p[3u*i]<<8|255u);
    case 3: EACH(o[i]=(uint32_t)p[3u*i]<<24|(uint32_t)p[3u*i+1u]<<16|(uint32_t)p[3u*i+2u]<<8|255u);
    case 4: EACH(const uint32_t v=__builtin_bswap16(h[i]); C565(v,8,24));
    case 5: EACH(const uint32_t v=__builtin_bswap16(h[i]); C555(v,8,24));
    case 6: EACH(o[i]=__builtin_bswap32(l[i])|255u);
    case 7: EACH(o[i]=l[i]<<8|255u);
    case 8: EACH(o[i]=__builtin_bswap32(l[i]>>8<<8)<<8|255u);
    case 9: EACH(o[i]=l[i]|255u);
    case 10: EACH(const uint32_t v=h[i]; C565(v,8,24));
    case 11: EACH(const uint32_t v=h[i]; C555(v,8,24));
    case 12: EACH(const uint32_t v=__builtin_bswap16(h[i]); C565(v,24,8));
    case 13: EACH(const uint32_t v=__builtin_bswap16(h[i]); C555(v,24,8));
    default: break;
    }
}
/* Position of every output pixel in the source, with blending only across pixel edges when enlarging */
static void axis(uint16_t *idx,uint16_t *frac,uint32_t out,uint32_t in)
{
    for(uint32_t i=0;i<out;i++){
        int64_t p=(int64_t)(2u*i+1u)*in*32768/out-32768;        /* 16.16 */
        if(p<0)p=0;
        uint32_t k=(uint32_t)(p>>16); int64_t f=p&0xffff;
        if(k>=in-1u){ k=in-1u; f=0; }
        if(out>=in){ f=(f-32768)*(int64_t)out/in+32768; if(f<0)f=0; if(f>65535)f=65536; }
        idx[i]=(uint16_t)k; frac[i]=(uint16_t)(f>>8);
    }
}
static void geometry(const struct view *v)
{
    const uint32_t h=v->modeh<<((v->modef>>2)&1u);               /* GMF_DOUBLESCAN */
    if(FBW*h<=FBH*v->modew){ outw=FBW; outh=FBW*h/v->modew; }else{ outh=FBH; outw=FBH*v->modew/h; }
    if(outw<1u)outw=1u;
    if(outh<1u)outh=1u;
    left=(FBW-outw)/2u; top=(FBH-outh)/2u;
    axis(xi,xf,outw,v->modew); axis(yi,yf,outh,v->modeh);
}
static inline uint32_t mix(uint32_t a,uint32_t b,uint32_t f)
{
    const uint32_t g=256u-f;
    return ((((a>>8)&0xff00ffu)*g+((b>>8)&0xff00ffu)*f)&0xff00ff00u)|((((a&0xff00ffu)*g+(b&0xff00ffu)*f)>>8)&0xff00ffu);
}
static uint32_t pitch; static const uint8_t *shadow_row(uint32_t y){ return (const uint8_t*)KVA(SHADOW_PA)+(uint64_t)y*7680u; }
static const uint32_t *scaled(uint32_t y)
{
    uint32_t *o=row[y&1u];
    if(rowno[y&1u]==(int32_t)y)return o;
    convert(src,shadow_row(y),cur.modew,cur.format);
    if(son && (int32_t)y>=sy && (int32_t)y<sy+(int32_t)sh)for(int32_t i=0;i<32;i++){
        const unsigned c=sprite[(int32_t)y-sy][i]; if(c && sx+i>=0 && sx+i<(int32_t)cur.modew)src[sx+i]=sprcol[c];
    }
    if(outw==cur.modew)memcpy(o,src,outw*4u);
    else for(uint32_t i=0;i<outw;i++){ const uint32_t k=xi[i],f=xf[i]; o[i]=f?mix(src[k],src[k+1u],f):src[k]; }
    rowno[y&1u]=(int32_t)y; return o;
}
static void touch_sprite(void){ for(int32_t y=sy;y<sy+(int32_t)sh;y++)if(son && y>=0 && y<(int32_t)cur.modeh)changed[y]=1; }
static void load_sprite(void)
{
    const uint32_t f=S->sprf; uint32_t h=S->sprh; memset(sprite,0,sizeof(sprite));
    if(f&0x10000u){ if(h>48u)h=48u; for(uint32_t y=0;y<h;y++){ const uint32_t a=IMAGE[2u*y],b=IMAGE[2u*y+1u]; for(unsigned x=0;x<32u;x++)sprite[y][x]=(uint8_t)(((a>>(31u-x))&1u)|(((b>>(31u-x))&1u)<<1)); } }
    else{
        const uint32_t z=(f>>17)&1u;                             /* big pointer: every pixel doubled */
        if(h>(48u>>z))h=48u>>z;
        for(uint32_t y=0;y<(h<<z);y++){ const uint32_t w=IMAGE[y>>z]; for(unsigned x=0;x<(16u<<z);x++){ const unsigned b=15u-(x>>z); sprite[y][x]=(uint8_t)(((w>>(16u+b))&1u)|(((w>>b)&1u)<<1)); } }
        h<<=z;
    }
    sh=h; for(unsigned i=0;i<3u;i++)sprcol[i+1u]=__builtin_bswap32(S->sprcol[i])|255u;
}
static int frame(void)
{
    struct view v={S->addr,S->width,S->format,S->modew,S->modeh,S->modef,S->clutseq,S->x,S->y};
    if(v.modew>MAXW)v.modew=MAXW;
    if(v.modeh>MAXROWS)v.modeh=MAXROWS;
    const uint32_t bpp=bytes_of(v.format); pitch=v.width*bpp;
    const int64_t start=(int64_t)(v.addr-VRAM_GA)+(int64_t)v.y*pitch+(int64_t)v.x*bpp;
    if(start<0 || start+(int64_t)(v.modeh-1u)*pitch+v.modew*bpp>(int64_t)VRAM_USE)return 0;   /* mode change under way */
    const int all=!was_on || memcmp(&v,&cur,sizeof(v));
    if(!was_on)h6_screen_show(0);
    if(!was_on || v.modew!=cur.modew || v.modeh!=cur.modeh || v.modef!=cur.modef){
        geometry(&v);
        for(uint32_t y=0;y<FBH;y++){ uint32_t *o=(uint32_t*)(FB+(uint64_t)y*FBP); for(uint32_t x=0;x<FBW;x++)o[x]=255u; }
        arm_flush_cache(FB,FBP*FBH);
    }
    if(!was_on || v.clutseq!=cur.clutseq)for(unsigned i=0;i<256u;i++)lut[i]=__builtin_bswap32(CLUT[i])|255u;
    cur=v; was_on=1;
    const uint8_t *m=(const uint8_t*)KVA(VRAM_PA)+start; const uint32_t n=cur.modew*bpp;
    int any=0;
    for(uint32_t y=0;y<cur.modeh;y++){
        const uint8_t *p=m+(uint64_t)y*pitch; uint8_t *q=(uint8_t*)shadow_row(y);
        __builtin_prefetch(p+pitch);
        changed[y]=(uint8_t)(all || memcmp(p,q,n)); if(changed[y]){ memcpy(q,p,n); any=1; }
    }
    const int on=S->spron!=0; const int32_t nx=S->sprx-cur.x,ny=S->spry-cur.y; const uint32_t seq=S->sprseq;
    if(on!=son || nx!=sx || ny!=sy || seq!=sseq){
        touch_sprite(); if(seq!=sseq){ load_sprite(); sseq=seq; }
        son=on; sx=nx; sy=ny; touch_sprite(); any=1;
    }
    if(!any)return 0;
    changed[cur.modeh]=0; rowno[0]=rowno[1]=-1;
    int32_t last=-2; uint32_t lk=0,lf=0;            /* -2: row 0 has no row above it to copy */
    for(uint32_t y=0;y<outh;y++){
        const uint32_t k=yi[y],f=yf[y];
        if(!changed[k] && !(f && changed[k+1u]))continue;
        uint32_t *o=(uint32_t*)(FB+(uint64_t)(top+y)*FBP)+left;
        if(last==(int32_t)y-1 && lk==k && lf==f)memcpy(o,(uint32_t*)(FB+(uint64_t)(top+y-1u)*FBP)+left,outw*4u);
        else{
            const uint32_t *a=scaled(k);
            if(!f)memcpy(o,a,outw*4u);
            else{ const uint32_t *b=scaled(k+1u); for(uint32_t i=0;i<outw;i++)o[i]=mix(a[i],b[i],f); }
        }
        arm_flush_cache((uintptr_t)o,outw*4u);
        last=(int32_t)y; lk=k; lf=f;
    }
    return 1;
}
int h6_rtg_service(uint64_t now,uint64_t freq)
{
    static uint64_t due;
    if(!h6_rtg_present)return 0;
    const int on=h6_rtg_active();
    if(now>=due){
        due=due+freq/50u>now?due+freq/50u:now+freq/50u;
        if(on){
            static int menu; static uint32_t seq;
            const int vis=h6_osd_visible(); const uint32_t q=h6_osd_seq();
            if(menu && !vis)was_on=0;                            /* menu closed: draw everything again */
            const int drawn=frame();
            if(vis && (drawn||!menu||q!=seq))h6_osd_draw(0);
            menu=vis; seq=q;
        }
        S->vbl=S->vbl+1u;
    }
    if(was_on && !on){ was_on=0; h6_screen_restart(); }
    return on;
}
