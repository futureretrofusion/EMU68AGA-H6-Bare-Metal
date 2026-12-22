/* SPDX-License-Identifier: GPL-2.0-or-later
 * R52: returnable U-Boot `go` program. H6 HDMI 1080p60 using the register state captured
 * from working LibreELEC on this TX6-P and the Linux dw-hdmi / sun8i-hdmi-phy sequence.
 * argv[1]: r = full init + encoder-forced red ; b = release force (framebuffer bars). */
#include <stdint.h>
#define ST ((volatile uint32_t*)0x4df00000UL)
#define FB 0x4b000000UL
#define CCM 0x03001000UL
#define DECCU 0x01000000UL
#define MIX 0x01100000UL
#define TTOP 0x06510000UL
#define TV 0x06515000UL
#define HC 0x06000000UL
#define PHY 0x06010000UL
unsigned long entry(int argc,char*const argv[]) __attribute__((section(".text.go"),used));
static uint32_t r32(uintptr_t a){return *(volatile uint32_t*)a;}
static void w32(uintptr_t a,uint32_t v){*(volatile uint32_t*)a=v;__asm__ volatile("dsb sy");}
static void s32(uintptr_t a,uint32_t b){w32(a,r32(a)|b);}
static uint8_t r8(unsigned r){return *(volatile uint8_t*)(HC+r);}
static void w8(unsigned r,unsigned v){*(volatile uint8_t*)(HC+r)=(uint8_t)v;__asm__ volatile("dsb sy");}
static void m8(unsigned r,unsigned m,unsigned v){w8(r,(r8(r)&~m)|(v&m));}
static uint64_t now(void){uint64_t t;__asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(t));return t;}
static void us(unsigned n){uint64_t f;__asm__ volatile("mrs %0,cntfrq_el0":"=r"(f));uint64_t e=now()+f/1000000u*n+1;while(now()<e);}
static void clean(uintptr_t a,uintptr_t n){for(uintptr_t p=a&~63UL;p<a+n;p+=64)__asm__ volatile("dc cvac,%0"::"r"(p));__asm__ volatile("dsb sy");}
static int pll(uintptr_t a,uint32_t v){w32(a,v);us(400);for(int i=0;i<200;i++){if(r32(a)&(1u<<28))return 1;us(500);}return 0;}
static int i2c_wait(void){for(int i=0;i<2000;i++){unsigned s=r8(0x108);if(s&3){w8(0x108,s);return (s&2)&&!(s&1);}us(10);}return 0;}
static int pw(unsigned a,unsigned v){w8(0x108,0xff);w8(0x3021,a);w8(0x3022,v>>8);w8(0x3023,v);w8(0x3026,0x10);return i2c_wait();}
static unsigned pr(unsigned a){w8(0x108,0xff);w8(0x3021,a);w8(0x3026,0x01);if(!i2c_wait())return 0xffffffffu;return (r8(0x3024)<<8)|r8(0x3025);}
/* {reg,value}: Linux H6 tables, 148.5 MHz, 8bpc, same write order as
 * hdmi_phy_configure_dwc_hdmi_3d_tx() */
static const uint16_t cfg[9][2]={{0x06,0x0051},{0x15,0x0002},{0x10,0x0019},{0x13,0},{0x17,0x0006},
    {0x19,0x0006},{0x09,0x8029},{0x0e,0x0270},{0x05,0x8000}};
static int phy_once(void){
    int bad=0;
    m8(0x3000,0x02,0x02); m8(0x3000,0x01,0);        /* SELDATAENPOL, SELDIPIF */
    m8(0x3000,0x08,0);                              /* GEN2_TXPWRON off */
    for(int i=0;i<5&&(r8(0x3004)&1);i++)us(1000);
    m8(0x3000,0x10,0x10);                           /* PDDQ */
    m8(0x3000,0x20,0x20);                           /* SVSRET: leave retention FIRST */
    w8(0x4005,1); w8(0x4005,0);                     /* gen2 reset, active high */
    w8(0x4007,1);                                   /* HEACPHY_RST */
    m8(0x3001,0x20,0x20); w8(0x3020,0x69); m8(0x3001,0x20,0);
    for(int i=0;i<9;i++)if(!pw(cfg[i][0],cfg[i][1]))bad|=1<<i;
    for(int i=0;i<9;i++)ST[32+i]=(cfg[i][0]<<16)|(pr(cfg[i][0])&0xffff); /* readback proof */
    m8(0x3000,0x08,0x08); m8(0x3000,0x10,0);        /* TXPWRON, PDDQ off */
    int l=0; for(;l<100;l++){if(r8(0x3004)&1)break;us(1000);}
    ST[9]=(uint32_t)l; if(l==100)bad|=0x8000;
    return bad;
}
static void dump(void){
    static const struct{uint32_t b;uint16_t n,s;} k[]={{DECCU,256,4},{MIX,256,4},{MIX+0x800,256,4},{MIX+0x1800,256,4},
        {TTOP,256,4},{TV,512,4},{PHY,256,4},{HC,32,1},{HC+0x1000,256,1},{HC+0x2000,64,1},{HC+0x3000,256,1},{HC+0x4000,64,1},{CCM,4096,4}};
    uintptr_t d=0x4df00200UL;
    for(unsigned i=0;i<sizeof(k)/sizeof(k[0]);i++){
        for(unsigned o=0;o<k[i].n;o+=k[i].s){
            if(k[i].s==4)*(volatile uint32_t*)(d+o)=r32(k[i].b+o); else *(volatile uint8_t*)(d+o)=*(volatile uint8_t*)((uintptr_t)k[i].b+o);
        } d+=k[i].n; }
    clean(0x4df00000UL,0x3000);
}
static void setup(void){
    static const uint32_t col[8]={0xffffff,0xffff00,0x00ffff,0x00ff00,0xff00ff,0xff0000,0x0000ff,0x000000};
    volatile uint32_t*f=(volatile uint32_t*)FB;
    for(unsigned y=0;y<1080;y++)for(unsigned x=0;x<1920;x++)
        f[y*1920u+x]=(y<8||y>=1072||x<8||x>=1912)?0xffffffffu:(y>=900?(0xff000000u|((x*255u/1919u)*0x010101u)):(0xff000000u|col[x/240u]));
    clean(FB,1920u*1080u*4u);
    ST[3]=pll(CCM+0x48,0xa0006202u);                /* VIDEO1 297 MHz */
    ST[4]=pll(CCM+0x60,0xa0001800u);                /* DE 600 MHz */
    w32(CCM+0x600,1u<<31); s32(CCM+0x60c,0x10001u);
    s32(CCM+0xb1c,0x30001u); w32(CCM+0xb00,0x81000001u); w32(CCM+0xb04,1u<<31); /* 148.5 MHz */
    s32(CCM+0xb5c,0x10001u); w32(CCM+0xb80,0x82000001u); s32(CCM+0xb9c,0x10001u);
    /* R53: SRAM C must be switched from CPU to the display engine before any DE access
     * (Linux sunxi_sram: reg 0x03000004 bit24, 1=cpu 0=de2; DT allwinner,sram). */
    ST[12]=r32(0x03000004UL); w32(0x03000004UL,ST[12]&~(1u<<24)); ST[13]=r32(0x03000004UL);
    us(10);
    ST[14]=r32(DECCU+0x10); ST[15]=r32(DECCU+0x24);
    w32(DECCU+0xc,0); w32(DECCU+0x10,0);            /* divider 1, mixer0 -> TCON0 path */
    w32(DECCU+8,5); w32(DECCU+4,5); w32(DECCU+0,5); /* as captured from Linux */
    us(100);
    /* DE3 mixer, cleared as Linux does (undefined after power-up) */
    for(unsigned r=0;r<0x3000;r+=4)w32(MIX+r,0);
    static const uint32_t off[]={0x20000,0x40000,0x50000,0x60000,0x70000,0x70800,0x71000,0x71800,0x72000,0x80000,0xa0000,0xa8000,0xd0000,0xd8000};
    for(unsigned i=0;i<sizeof(off)/4;i++)w32(MIX+off[i],0);
    uintptr_t u=MIX+0x1800,b=MIX+0x800; const uint32_t sz=0x0437077fu;
    w32(MIX,1); w32(MIX+0xc,sz);
    w32(u+0,0xff000401u); w32(u+4,sz); w32(u+8,0); w32(u+0xc,7680); w32(u+0x10,FB); w32(u+0x88,sz);
    w32(b+4,0xff000000u); w32(b+8,sz); w32(b+0xc,0); w32(b+0x80,1); w32(b+0x88,0xff000000u); w32(b+0x8c,sz);
    for(int i=0;i<4;i++)w32(b+0x90+4*i,0x03010301u);
    w32(b+0,0x101); w32(MIX+8,1);
    /* TCON TOP + TCON TV0: captured Linux 1080p60 values */
    w32(TTOP+0x1c,2); w32(TTOP+0x20,0x10100000u);
    w32(TV+0x90,0);
    w32(TV+0x94,0x077f0437u); w32(TV+0x98,0x077f0437u); w32(TV+0x9c,0x077f0437u);
    w32(TV+0xa0,0x089700bfu); w32(TV+0xa4,0x08ca0028u); w32(TV+0xa8,0x002b0004u);
    w32(TV+0x88,0x03000000u); w32(TV+0x8c,0xffffffffu); w32(TV+0xf0,0); w32(TV+0xf4,0);
    w32(TV+0,0x80000001u); w32(TV+0x90,0x800001e0u);
    /* DW HDMI, order of dw_hdmi_setup() */
    w32(PHY+4,(r32(PHY+4)&0xffffu)|0x80c00000u);
    w8(0x1ff,3); w8(0x3027,0x08); w8(0x3028,0x88);
    static const uint8_t fc[14]={0x78,0x80,0x07,0x18,0x01,0x38,0x04,0x2d,0x58,0x00,0x2c,0x00,0x04,0x05};
    for(int i=0;i<14;i++)w8(0x1000+i,fc[i]);
    int e=phy_once(); e|=phy_once(); ST[5]=(uint32_t)e;
    w8(0x1011,12); w8(0x1012,32); w8(0x1013,1); w8(0x1014,0x0b); w8(0x1015,0x16); w8(0x1016,0x21);
    w8(0x4001,0x7e); w8(0x4001,0x7c); w8(0x4004,0);
    /* AVI InfoFrame: RGB full range, 16:9, VIC 16; GCP clear AVMUTE */
    w8(0x1017,0); w8(0x1019,0x60); w8(0x101a,0x28); w8(0x101b,0x08); w8(0x101c,16); w8(0x1018,1);
    w8(0x801,0); w8(0x803,0); w8(0x802,0x27); w8(0x804,0x47);
    w8(0x200,1); w8(0x201,7); for(int i=0x202;i<0x208;i++)w8(i,0);
    w8(0x4002,0xfd); for(int i=0;i<4;i++)w8(0x1000,0x78);   /* clear overflow: TMDS reset */
}
unsigned long entry(int argc,char*const argv[]){
    char c=(argc>=2)?argv[1][0]:'r';
    if(c=='r'){
        for(int i=0;i<0xc00;i++)ST[i]=0;
        ST[0]=0x32355652u; ST[1]=1; setup();
        w8(0x1219,0); w8(0x121a,0); w8(0x121b,0xff); w8(0x1200,1); ST[1]=2;
    } else { w8(0x1200,0); ST[1]=3; }
    us(100000);
    ST[6]=r8(0x3004); ST[7]=r8(0x3000); uint32_t l1=r32(TV+0xfc); us(3000); ST[8]=(l1<<16)|(r32(TV+0xfc)&0xffff);
    ST[10]=r32(MIX+4); ST[11]=r8(0x102); 
    dump(); return 0;
}
