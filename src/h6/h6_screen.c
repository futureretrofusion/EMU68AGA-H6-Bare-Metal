/* SPDX-License-Identifier: GPL-2.0-only
 * H6 1280x720 50 Hz presentation: AGA picture with the AGAStorm display options, their menu, and CPU
 * clock setup. Options, shapes and menu follow AGA-STORM 1.125 (aga_hvs.c, stormaga_pi5_video_blit.c).
 * Three buffers: a picture is drawn out of sight and shown at the next vertical blank. */
#include <stdint.h>
#include <string.h>
#include "support.h"
#include "config.h"
#include "tlsf.h"
#include "mmu.h"
#include "h6_screen.h"
#include "h6_ohci_hid.h"
#include "h6_hdd.h"
#include "h6_audio.h"
#define FBPA 0x4b000000u
#define FBVA 0xffffff904b000000ULL
#define DW 1280u
#define DH 720u
#define PITCH (DW*4u)
#define FBSZ (PITCH*DH)
#define NBUF 3u
#define W 800u
#define H 286u
#define DE 0x01100000UL              /* display engine: mixer 0, its picture layer at +0x1800 */
extern const uint32_t topaz8_charloc[];
extern const uint8_t topaz8_chardata[];
static uint32_t cpu_mhz;
uint32_t h6_cpu_hz(void){ return cpu_mhz*1000000u; }
static inline uint64_t now(void){ uint64_t t; __asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(t)); return t; }
static inline uint64_t freq(void){ uint64_t f; __asm__ volatile("mrs %0,cntfrq_el0":"=r"(f)); return f; }
static inline uint32_t *line(unsigned b,uint32_t y){ return (uint32_t*)(FBVA+(uint64_t)b*FBSZ+(uint64_t)y*PITCH); }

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
static void us(uint32_t n){ const uint64_t e=now()+freq()*n/1000000u; while(now()<e){} }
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

/* ---- options ---- */
enum { SCAN,LOOK,SIZE,SCALE,LIGHT,CLOSE,NROW };
static uint32_t opt[NROW]={0,0,1,0,0,0};                    /* start: sharp, 720x272, 4:3 */
static const uint8_t omax[NROW]={4,2,2,2,4,0};
static uint32_t osd_open,osd_row,osd_seq;
int h6_osd_visible(void){ return (int)__atomic_load_n(&osd_open,__ATOMIC_ACQUIRE); }
uint32_t h6_osd_seq(void){ return __atomic_load_n(&osd_seq,__ATOMIC_ACQUIRE); }
/* USB core. 1 open/close, 2 up, 3 down, 4 left, 5 right, 6 enter, 7 escape */
void h6_osd_control(unsigned c)
{
    uint32_t r=osd_row;
    if(c==1u)__atomic_store_n(&osd_open,osd_open^1u,__ATOMIC_RELEASE);
    else if(!osd_open)return;
    else if(c==2u)osd_row=(r+NROW-1u)%NROW;
    else if(c==3u)osd_row=(r+1u)%NROW;
    else if(c==7u || (r==CLOSE && c>=5u))__atomic_store_n(&osd_open,0u,__ATOMIC_RELEASE);
    else if(r<CLOSE){ const uint32_t n=opt[r]; __atomic_store_n(&opt[r],c==4u?(n?n-1u:omax[r]):(n>=omax[r]?0u:n+1u),__ATOMIC_RELEASE); }
    __atomic_add_fetch(&osd_seq,1u,__ATOMIC_ACQ_REL);
}

/* ---- menu ---- */
#define COLS 22u
#define LINES 16u
static char stat[LINES][COLS+1u];
static const char gchars[]="0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ %:.-<>/()+";
static const uint8_t gfont[][7]={
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},   /* 0 1 */
    {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E},   /* 2 3 */
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},   /* 4 5 */
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, {0x1F,0x01,0x02,0x04,0x08,0x08,0x08},   /* 6 7 */
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},   /* 8 9 */
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E},   /* A B */
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C},   /* C D */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10},   /* E F */
    {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, {0x11,0x11,0x11,0x1F,0x11,0x11,0x11},   /* G H */
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, {0x07,0x02,0x02,0x02,0x02,0x12,0x0C},   /* I J */
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, {0x10,0x10,0x10,0x10,0x10,0x10,0x1F},   /* K L */
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, {0x11,0x11,0x19,0x15,0x13,0x11,0x11},   /* M N */
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10},   /* O P */
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11},   /* Q R */
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, {0x1F,0x04,0x04,0x04,0x04,0x04,0x04},   /* S T */
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, {0x11,0x11,0x11,0x11,0x11,0x0A,0x04},   /* U V */
    {0x11,0x11,0x11,0x15,0x15,0x15,0x0A}, {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11},   /* W X */
    {0x11,0x11,0x11,0x0A,0x04,0x04,0x04}, {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F},   /* Y Z */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, {0x18,0x19,0x02,0x04,0x08,0x13,0x03},   /* space % */
    {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}, {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C},   /* : . */
    {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, {0x02,0x04,0x08,0x10,0x08,0x04,0x02},   /* - < */
    {0x08,0x04,0x02,0x01,0x02,0x04,0x08}, {0x00,0x01,0x02,0x04,0x08,0x10,0x00},   /* > / */
    {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, {0x08,0x04,0x02,0x02,0x02,0x04,0x08},   /* ( ) */
    {0x00,0x04,0x04,0x1F,0x04,0x04,0x00} };                                       /* + */
#define OSDW 560u
#define OSDH 408u
#define OSDX ((DW-OSDW)/2u)
#define OSDY ((DH-OSDH)/2u)
static void rect(unsigned b,uint32_t x,uint32_t y,uint32_t w,uint32_t h,uint32_t c)
{
    const uint32_t v=__builtin_bswap32(c);
    for(uint32_t j=y;j<y+h && j<DH;j++){ uint32_t *o=line(b,j); for(uint32_t i=x;i<x+w && i<DW;i++)o[i]=v; }
}
static void big(unsigned b,uint32_t x,uint32_t y,const char *s,uint32_t c)
{
    for(;*s;s++,x+=12u){
        unsigned g=36u; for(unsigned i=0;gchars[i];i++)if(gchars[i]==*s){ g=i; break; }
        for(unsigned r=0;r<7u;r++)for(unsigned k=0;k<5u;k++)if(gfont[g][r]&(0x10u>>k))rect(b,x+2u*k,y+2u*r,2u,2u,c);
    }
}
static void small(unsigned b,uint32_t x,uint32_t y,const char *s,uint32_t c)
{
    const uint32_t v=__builtin_bswap32(c);
    for(;*s;s++,x+=8u){
        const uint8_t ch=(uint8_t)*s; if(ch<32u||ch>126u)continue;
        const uint8_t *g=&topaz8_chardata[(topaz8_charloc[ch-32u]>>16)>>3];
        for(unsigned r=0;r<16u;r++){ uint32_t *o=line(b,y+r)+x; const uint8_t bits=g[(r/2u)*192u]; for(unsigned k=0;k<8u;k++)if(bits&(0x80u>>k))o[k]=v; }
    }
}
void h6_osd_draw(unsigned b)
{
    static const char *const label[NROW]={"SCANLINES","LOOK","SIZE","SCALE","BRIGHTNESS","CLOSE"};
    static const char *const value[NROW][5]={{"OFF","25%","50%","75%","100%"},{"SHARP","SMOOTH","TV","",""},
        {"FULL","720X272","640X256","",""},{"4:3","INTEGER","FILL","",""},{"100%","110%","120%","135%","150%"},{"","","","",""}};
    const uint32_t x=OSDX,y=OSDY,sel=osd_row%NROW;
    rect(b,x,y,OSDW,OSDH,0x071523u); rect(b,x,y,OSDW,3u,0x37b7dfu);
    big(b,x+16u,y+12u,"AGASTORM 1.125  H6 VIDEO  R76",0xeffaffu);
    big(b,x+16u,y+36u,"CTRL LALT F12  ARROWS  ENTER  ESC",0x95c4d4u);
    for(unsigned r=0;r<NROW;r++){
        const uint32_t ry=y+67u+r*28u,n=opt[r];
        if(r==sel){ rect(b,x+12u,ry-3u,OSDW-24u,25u,0x17506cu); big(b,x+22u,ry,">",0xffd86au); }
        big(b,x+44u,ry,label[r],0xe7f3ffu); big(b,x+350u,ry,value[r][n<=omax[r]?n:0u],0x8be0ffu);
    }
    rect(b,x+12u,y+240u,OSDW-24u,1u,0x17506cu);
    for(unsigned i=0;i<LINES;i++)small(b,x+22u+(i&1u)*270u,y+248u+(i/2u)*16u,stat[i],i<8u?0xa8c4d8u:0x6f8ca0u);
    small(b,x+22u,y+384u,"CTRL LSHIFT F10: AMIGA REBOOT   CTRL LSHIFT F11: ARM REBOOT",0xffd86au);
    arm_flush_cache((uintptr_t)line(b,y),OSDH*PITCH);
}

/* ---- picture ---- */
static uint32_t *shadow;                                    /* source rows as last looked at */
static uint32_t rowver[2u*H],ver,bufver[NBUF],cur;
static uint8_t dirtyb[NBUF]={1,1,1},osdin[NBUF];
static uint64_t gone[NBUF];                                 /* when a buffer was last taken off the screen */
static uint16_t xi[DW],xf[DW],yi[DH],yf[DH],rowf[DH];
static uint32_t dx,dy,dw,dh,cx,cy,cw,ch; static uint8_t light[256];
static uint32_t hrow[2][DW] __attribute__((aligned(64))),tmp[W+4u] __attribute__((aligned(64))); static int32_t hno[2];
static uint32_t cfg=0xffffffffu,look,lit;
void h6_screen_show(unsigned b)
{
#ifndef H6_TEST_VIRTIO
    wr32le(DE+0x1810u,FBPA+b*FBSZ); __asm__ volatile("dsb sy");
    wr32le(DE+0x08u,1u); __asm__ volatile("dsb sy");        /* taken over at the next vertical blank */
#endif
    if(b!=cur)gone[cur]=now();
    cur=b;
}
/* CPU0, before the other cores run: the allocator and the page tables are not shared */
void h6_screen_init(void)
{
    shadow=(uint32_t*)tlsf_malloc_aligned(tlsf,W*2u*H*4u,64u);
#ifndef H6_TEST_VIRTIO
    mmu_map(DE,DE,0x2000UL,MMU_ACCESS|MMU_NS|MMU_ATTR_DEVICE,0);
#endif
}
/* RTG drew on the screen: nothing in any buffer is ours any more */
void h6_screen_restart(void){ cfg=0xffffffffu; }
/* Position of each output pixel in the source. sharp: solid pixels, blended only where an edge falls
 * inside an output pixel, so that all source pixels look the same size at any scale. */
static void axis(uint16_t *idx,uint16_t *frac,uint32_t out,uint32_t in,int sharp)
{
    for(uint32_t i=0;i<out;i++){
        int64_t p=(int64_t)(2u*i+1u)*in*32768/out-32768;    /* 16.16 */
        if(p<0)p=0;
        uint32_t k=(uint32_t)(p>>16); int64_t f=p&0xffff;
        if(k>=in-1u){ k=in-1u; f=0; }
        else if(sharp && out>=in){ f=(f-32768)*(int64_t)out/in+32768; if(f<0)f=0; if(f>65535)f=65536; }
        idx[i]=(uint16_t)k; frac[i]=(uint16_t)(f>>8);
    }
}
static void geometry(int woven)
{
    /* AGA-STORM 1.125: what a TV shows and the standard screen, measured from six games */
    static const uint16_t crop[3][4]={{0,0,800,286},{74,10,720,272},{114,18,640,256}};
    static const uint8_t bright[5]={100,110,120,135,150};
    const uint32_t size=opt[SIZE],scale=opt[SCALE],scan=opt[SCAN];
    look=opt[LOOK]; lit=opt[LIGHT];
    cx=crop[size][0]; cy=crop[size][1]; cw=crop[size][2]; ch=crop[size][3];
    dw=DW; dh=DH;
    if(scale!=2u){                                          /* a hires pixel is 0.52 of a PAL line high */
        const uint32_t sw=cw*520u,sh=ch*1000u;
        dh=DH; dw=(uint32_t)((uint64_t)DH*sw/sh);
        if(dw>DW){ dw=DW; dh=(uint32_t)((uint64_t)DW*sh/sw); }
        if(scale==1u){ dh=dh/ch*ch; dw=(uint32_t)((uint64_t)dh*sw/sh); }
    }
    dx=(DW-dw)/2u; dy=(DH-dh)/2u;
    const uint32_t lines=ch;
    if(woven){ cy*=2u; ch*=2u; }
    axis(xi,xf,dw,cw,look==0u); axis(yi,yf,dh,ch,look==0u);
    /* the gap between two lines is one output row high and lies at the end of each line; where it falls
     * between two rows both take their share, so that every gap is equally dark */
    const uint32_t gap=(lines<<16)/dh;
    for(uint32_t y=0;y<dh;y++){
        uint32_t o=0;
        if(scan && !woven && dh>=2u*lines){
            const uint32_t s0=(uint32_t)(((uint64_t)y*lines<<16)/dh),s1=s0+gap,e=((s0>>16)+1u)<<16;
            const uint32_t lo=s0>e-gap?s0:e-gap,hi=s1<e?s1:e; if(hi>lo)o=(hi-lo)*256u/gap;
            if(o>256u)o=256u;
        }
        rowf[y]=(uint16_t)(256u-scan*64u*o/256u);
    }
    for(uint32_t i=0;i<256u;i++){ const uint32_t v=i*bright[lit]/100u; light[i]=(uint8_t)(v>255u?255u:v); }
}
static inline uint32_t mix(uint32_t a,uint32_t b,uint32_t f)
{
    const uint32_t g=256u-f;
    return ((((a&0xff00ffu)*g+(b&0xff00ffu)*f)>>8)&0xff00ffu)|((((a&0xff00u)*g+(b&0xff00u)*f)>>8)&0xff00u);
}
static const uint32_t *across(uint32_t k)
{
    uint32_t *o=hrow[k&1u]; const uint32_t *s=shadow+(uint64_t)(cy+k)*W+cx;
    if(hno[k&1u]==(int32_t)k)return o;
    hno[k&1u]=(int32_t)k;
    if(look==2u){                                           /* TV: the mean of four pixels across */
        for(uint32_t i=0;i<cw;i++){
            const uint32_t a=s[i?i-1u:0u],b=s[i],c=s[i+1u<cw?i+1u:cw-1u],d=s[i+2u<cw?i+2u:cw-1u];
            tmp[i]=((((a&0xff00ffu)+(b&0xff00ffu)+(c&0xff00ffu)+(d&0xff00ffu))>>2)&0xff00ffu)|((((a&0xff00u)+(b&0xff00u)+(c&0xff00u)+(d&0xff00u))>>2)&0xff00u);
        }
        s=tmp;
    }
    if(lit){ for(uint32_t i=0;i<cw;i++){ const uint32_t v=s[i]; tmp[i]=(uint32_t)light[(v>>16)&255u]<<16|(uint32_t)light[(v>>8)&255u]<<8|light[v&255u]; } s=tmp; }
    for(uint32_t i=0;i<dw;i++){ const uint32_t j=xi[i],f=xf[i]; o[i]=f?mix(s[j],s[j+1u],f):s[j]; }
    return o;
}
static void down(uint32_t *restrict o,const uint32_t *restrict a,const uint32_t *restrict b,uint32_t f,uint32_t m)
{
    const uint32_t n=dw;
    if(!f && m==256u)for(uint32_t i=0;i<n;i++)o[i]=__builtin_bswap32(a[i]);
    else if(!f)for(uint32_t i=0;i<n;i++)o[i]=__builtin_bswap32(mix(0,a[i],m));
    else if(m==256u)for(uint32_t i=0;i<n;i++)o[i]=__builtin_bswap32(mix(a[i],b[i],f));
    else for(uint32_t i=0;i<n;i++)o[i]=__builtin_bswap32(mix(0,mix(a[i],b[i],f),m));
}
void h6_screen_update(const uint32_t *px,int woven)
{
    if(!px||!shadow)return;
    const unsigned b=(cur+1u)%NBUF; const uint64_t t=now();
    if(gone[b] && t-gone[b]<freq()/45u)return;              /* may still be on the screen; the next frame catches up */
    const uint32_t want=(woven?1u:0u)|opt[SCAN]<<4|opt[LOOK]<<8|opt[SIZE]<<12|opt[SCALE]<<16|opt[LIGHT]<<20;
    const int all=want!=cfg,osd=h6_osd_visible();
    if(all){ geometry(woven); cfg=want; for(unsigned i=0;i<NBUF;i++)dirtyb[i]=1; }
    ver++;
    int any=all||osd||osdin[cur];
    for(uint32_t y=0;y<ch;y++){
        const uint64_t *s=(const uint64_t*)(px+(uint64_t)(cy+y)*W); uint64_t *d=(uint64_t*)(shadow+(uint64_t)(cy+y)*W); unsigned i=0;
        if(!all){ while(i<W/2u && s[i]==d[i])i++; if(i==W/2u)continue; }
        for(;i<W/2u;i++)d[i]=s[i];
        rowver[y]=ver; any=1;
    }
    if(!any)return;
    const int full=dirtyb[b]; const uint32_t seen=bufver[b]; const int under=osd||osdin[b];
    if(full){ memset(line(b,0),0,FBSZ); arm_flush_cache((uintptr_t)line(b,0),FBSZ); dirtyb[b]=0; }
    else if(osdin[b] && !osd){                              /* menu closed: also clear it off the borders */
        rect(b,OSDX,OSDY,OSDW,OSDH,0); arm_flush_cache((uintptr_t)line(b,OSDY),OSDH*PITCH);
    }
    hno[0]=hno[1]=-1;
    for(uint32_t y=0;y<dh;y++){
        const uint32_t k=yi[y],f=yf[y],oy=dy+y;
        if(!full && rowver[k]<=seen && !(f && rowver[k+1u]>seen) && !(under && oy>=OSDY && oy<OSDY+OSDH))continue;
        uint32_t *o=line(b,oy)+dx; const uint32_t *p=across(k);
        down(o,p,f?across(k+1u):p,f,rowf[y]);
        arm_flush_cache((uintptr_t)o,dw*4u);
    }
    if(osd)h6_osd_draw(b);
    osdin[b]=(uint8_t)osd; bufver[b]=ver;
    h6_screen_show(b);
}

/* ---- status lines of the menu ---- */
static unsigned put(char *o,unsigned l,const char *s){ while(*s)o[l++]=*s++; return l; }
static unsigned dec(char *o,unsigned l,uint32_t v){ char t[12]; unsigned n=0; do{ t[n++]=(char)('0'+v%10u); v/=10u; }while(v); while(n)o[l++]=t[--n]; return l; }
static void text(unsigned n,const char *s,unsigned l){ for(unsigned i=0;i<COLS;i++)stat[n][i]=i<l?s[i]:' '; }
void h6_screen_status(uint32_t fps10,uint32_t fast_mb,int cores,uint32_t pc)
{
    char s[80]; unsigned l;
    l=put(s,0,"R76 "); l=dec(s,l,cpu_mhz); l=put(s,l,"MHZ X"); s[l++]=(char)('0'+cores); text(0,s,l);
    l=put(s,0,"AGA "); l=dec(s,l,fps10/10u); s[l++]='.'; s[l++]=(char)('0'+fps10%10u); l=put(s,l,"FPS"); if(cfg&1u)l=put(s,l," LACE"); text(1,s,l);
    l=put(s,0,"FAST "); l=dec(s,l,fast_mb); l=put(s,l,"M"); text(2,s,l);
    { char u[48]; h6_usb_status(u,sizeof(u)); l=0; while(u[l]&&l<COLS){ s[l]=u[l]; l++; } text(3,s,l); }
    l=put(s,0,"HD ");
    if(h6_hdd_state==1){ l=dec(s,l,h6_hdd_reads/2048u); l=put(s,l,"M"); if(h6_hdd_errors){ l=put(s,l," ERR"); l=dec(s,l,h6_hdd_errors); } }
    else if(!h6_hdd_state)l=put(s,l,"NONE"); else { l=put(s,l,"E"); l=dec(s,l,(uint32_t)-h6_hdd_state); }
    text(4,s,l);
    l=put(s,0,"SND ");
    if(h6_audio_state>0){ l=put(s,l,"OK"); if(h6_audio_nolock)l=put(s,l," NOLOCK"); if(h6_audio_resyncs){ l=put(s,l," R"); l=dec(s,l,h6_audio_resyncs%100000u); } const unsigned q=h6_audio_hdmi(); if(q){ l=put(s,l," H"); l=dec(s,l,q); } }
    else if(!h6_audio_state)l=put(s,l,"OFF"); else { l=put(s,l,"E"); l=dec(s,l,(uint32_t)-h6_audio_state); }
    text(5,s,l);
    { static uint32_t last; const uint32_t t=h6_audio_i2s();       /* clock seen by HDMI, samples sent per second */
      l=put(s,0,"CTS "); l=dec(s,l,h6_audio_cts()); l=put(s,l," I"); l=dec(s,l,t-last); last=t; text(6,s,l); }
    l=put(s,0,"PC "); for(int i=28;i>=0;i-=4)s[l++]="0123456789ABCDEF"[(pc>>i)&15u];
    text(7,s,l);
    for(unsigned k=0;k<8u;k++){ h6_usb_diag(k,s); for(l=0;s[l]&&l<COLS;)l++; text(8u+k,s,l); }
    __atomic_add_fetch(&osd_seq,1u,__ATOMIC_ACQ_REL);
}
