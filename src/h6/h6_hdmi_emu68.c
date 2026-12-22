/* SPDX-License-Identifier: GPL-2.0-or-later
 * StormAGA H6 R08 native display test (Linux-free, U-Boot booti handoff).
 * Ported register order and macros from released Linux sunxi DRM/CCU/TCON
 * and U-Boot DesignWare HDMI, with the H6 74.25MHz PHY table.
 * Board hardware NOT yet tested. H6 REGISTERS ONLY. No NAND/MMC/USB writes.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef unsigned int uint;
typedef unsigned long ulong;
struct udevice; struct display_timing;
#include "dw_hdmi.h"
#include "support.h"
#include "h6_phy_i2c_status.h"
#include "stormaga_h6_video_contract.h"

extern void h6r09_trace(uint32_t stage, uint32_t data);
#define B(n) (UINT32_C(1)<<(n))
#define CCM 0x03001000UL
#define DECCU 0x01000000UL
#define MIX 0x01100000UL
#define TTOP 0x06510000UL
#define TV 0x06515000UL
#define HCTRL 0x06000000UL
#define PHY 0x06010000UL

static uint32_t read32(uintptr_t a){return rd32le(a);}
static void write32(uintptr_t a,uint32_t v){wr32le(a,v);}
static void set32(uintptr_t a,uint32_t bits){write32(a,read32(a)|bits);}
static void mod32(uintptr_t a,uint32_t mask,uint32_t bits){
    write32(a,(read32(a)&~mask)|(bits&mask));
}
static uint8_t dw_read(unsigned r){return *(volatile uint8_t *)(HCTRL+r);}
static void dw_write(unsigned r,uint8_t v){*(volatile uint8_t *)(HCTRL+r)=v;}
static void dw_mod(unsigned r,uint8_t mask,uint8_t v){
    dw_write(r,(uint8_t)((dw_read(r)&~mask)|(v&mask)));
}
static uint64_t ticks(void){uint64_t t;__asm__ volatile("isb; mrs %0,cntvct_el0":"=r"(t)::"memory");return t;}
static uint64_t tickrate(void){uint64_t f;__asm__ volatile("mrs %0,cntfrq_el0":"=r"(f));return f;}
static void delay_us(uint32_t us) {
    uint64_t f=tickrate();if(f<1000000ULL || f>200000000ULL)return;
    uint64_t end=ticks()+((uint64_t)us*(f/1000ULL)+999ULL)/1000ULL;
    while((int64_t)(ticks()-end)<0) __asm__ volatile("yield":::"memory");
}
static int wait32(uintptr_t a,uint32_t bits,unsigned timeout_ms) {
    uint64_t f=tickrate();if(f<1000000ULL || f>200000000ULL)return 0;
    uint64_t end=ticks() + (f/1000ULL)*(uint64_t)timeout_ms;
    while((int64_t)(ticks()-end)<0)if((read32(a)&bits)==bits)return 1;
    return 0;
}
static void log(const char *s);
extern void uart_puts_asm(const char *);

/* U-Boot's UART0 logging is *optional*, never used to detect visual success. */
static void log(const char *s){uart_puts_asm(s);}

/* H6 mainline CCU NM video PLL: rate=24MHz*(N+1)/(M+1)/4.
 * R07 readback VIDEO1=0x6203 => N=99, input_div=2 -> 297MHz.
 * Set exact source fields, enable and check lock bit28. */
/* H6 CCU fix carried from Linux ccu-sun50i-h6.c lines 1215-1230:
 *  - video PLL LOCK_ENABLE is bit29; hardware lock status is bit28.
 *  - clear video PLL output test divider bit0.
 * Actual R09 returned 0x80006203, lock bit=0; R10 should write
 * 0xA0006202 then observe bit28, if PLL can lock at 297MHz.
 */
static int set_video1_297(void){
    const uintptr_t a=CCM+0x048;
    uint32_t r=read32(a);
    r&=~(B(31)|B(29)|0xff00u|0x07u);
    r|=B(31)|B(29)|(98u<<8)|(1u<<1);
    write32(a,r);
    h6r09_trace(0x10u,read32(a)); /* expected 0xa0006202; H6 lock_ENABLE bit29 */
    delay_us(400u);
    return wait32(a,B(28),70u);
}
/* PLL DE: 24*25 =600MHz, source U-Boot/Linux ccu-sun50i-h6.c */
static int set_de_600(void) {
    const uintptr_t a=CCM+0x060;
    mod32(a,B(31)|B(29)|0xff00u|0x07u,B(31)|B(29)|(24u<<8));
    h6r09_trace(0x14u,read32(a));  /* expected 0xa0001800 before lock */
    delay_us(400u);
    return wait32(a,B(28),70u);
}
static int h6_display_clocks(void) {
    log("H6R14: enabling H6 display/video PLLs\r\n");
    if(!set_video1_297()){h6r09_trace(0xe1u,read32(CCM+0x048));log("H6R14 FAIL: VIDEO1 PLL lock\r\n");return 1;}
    h6r09_trace(0x11u,read32(CCM+0x048));
    if(!set_de_600()){h6r09_trace(0xe2u,read32(CCM+0x060));log("H6R14 FAIL: DE PLL lock\r\n");return 2;}
    h6r09_trace(0x12u,read32(CCM+0x060));
    /* Linux CCU H6 DE module and bus, source PLL_DE and 600MHz */
    write32(CCM+0x600,B(31));       /* M=1, parent PLL DE */
    set32(CCM+0x60c,B(16)|B(0));    /* deassert reset + bus gate */
    /* H6 DE3 subclock gates and reset (ccu-sun8i-de2.c) */
    write32(DECCU+0x0c,0u);         /* MIXER0 rate divider=1 */
    set32(DECCU+0x08,B(0));         /* mixer0 reset deassert */
    set32(DECCU+0x04,B(0));         /* mixer0 bus gate */
    set32(DECCU+0x00,B(0));         /* mixer0 module gate */
    /* H6 CCU parent: hdmi index1=video1 at 297MHz, divider 4
     * gives 74.25 MHz TMDS. (Initial experimental parent selection.)
     */
    write32(CCM+0xb00,B(31)|(1u<<24)|3u);
    write32(CCM+0xb04,B(31));       /* slow clock 24MHz */
    set32(CCM+0xb1c,B(16)|B(0));    /* HDMI bus reset + gate */
    /* HDMI PHY reset H6 H6_CCUMAP reset HDMI_SUB is bit17 */
    set32(CCM+0xb1c,B(17));
    set32(CCM+0xb5c,B(16)|B(0));    /* TCON TOP reset + gate */
    write32(CCM+0xb80,B(31)|(2u<<24)|3u); /* TCON TV: video1 /4 */
    set32(CCM+0xb9c,B(16)|B(0));    /* TCON TV reset + gate */
    __asm__ volatile("dsb sy":::"memory");
    h6r09_trace(0x13u,read32(CCM+0xb00));
    return 0;
}
/* Returnable no-serial preliminary test: enable/check H6 display PLL
 * and gates without accessing DE3/TCON or HDMI PHY yet.
 * U-Boot saves this stage to R10PLL.BIN before starting full display.
 */
int h6_video_clocks_only(void) {
    return h6_display_clocks();
}
static uint32_t sz(unsigned w,unsigned h){
    return ((uint32_t)(h-1u)<<16)|(w-1u);
}
static void h6_de3_mixer(uint32_t framebuffer_pa)
{
    /* UI0 is channel 1; H6 DE3 channel stride 0x800, UI plane 0. */
    const uintptr_t ui=MIX+0x1000+0x800;
    const uintptr_t bld=MIX+0x0800;
    /* Original DRM driver resets DE3 0x3000-byte mixer region. Only reset
     * documented clock/blender UI regs here; do not write into other engines. */
    /* R50: DE3 registers are undefined at power-up. Linux sun8i_mixer clears the whole
     * mixer unit and disables unused sub-engines before enabling it; without this the
     * blender, CSC and layers run on random data and output a solid random colour. */
    for(uintptr_t r=0;r<0x3000u;r+=4u)write32(MIX+r,0u);
    static const uint32_t de3_off[]={0x20000u,0x40000u,0x50000u,0x60000u, /* VI/UI scalers */
        0x70000u,0x70800u,0x71000u,0x71800u,0x72000u,   /* FCE PEAK LCTI BLS FCC */
        0x80000u,0xa0000u,0xa8000u,0xd0000u,0xd8000u};  /* DNS DRC FMT CDC0 CDC1 */
    for(unsigned i=0;i<sizeof(de3_off)/sizeof(de3_off[0]);i++)write32(MIX+de3_off[i],0u);
    write32(MIX+0x0000,1);
    write32(MIX+0x000c,sz(1280u,720u));
    write32(ui+0x00,B(0)|(4u<<8)|(0xffu<<24)); /* UI layer0 XRGB8888 */
    write32(ui+0x04,sz(1280u,720u));
    write32(ui+0x08,0u);            /* coord 0,0 */
    write32(ui+0x0c,5120u);        /* pitch */
    write32(ui+0x10,framebuffer_pa);
    write32(ui+0x88,sz(1280u,720u));
    /* linux sun8i_mixer_commit:
     * SUN8I_MIXER_BLEND_ATTR_INSIZE(base,0)=(base+0x08),
     * SUN8I_MIXER_BLEND_ATTR_COORD(base,0)=(base+0x0c).
     * R10 omitted INSIZE so pipe 0 was fed a zero-size input.
     */
    write32(bld+0x08,sz(1280u,720u));
    write32(bld+0x0c,0u);
    write32(bld+0x88,0xff000000u);  /* mixer background black */
    write32(bld+0x8c,sz(1280u,720u));
    write32(bld+0x90,0x03010301u);
    write32(bld+0x80,1u);          /* route CH1 to pipe0 */
    write32(bld+0x04,0xff000000u);  /* pipe0 fill colour black */
    write32(bld+0x00,B(8)|B(0));   /* pipe0 + fill enable, as working Linux (0x101) */
    h6r09_trace(0x21u,read32(MIX+0x0004));
    write32(MIX+0x0008,B(0));       /* deferred register update */
    __asm__ volatile("dsb sy":::"memory");
}
static void h6_tcon720(void) {
    /* Linux H6 TCON TOP: DE mixer0 -> TCON2 (TV0), TCON2 -> HDMI. */
    /* R13 working Linux TX6-P: TCON TOP 0x1c = 0x00000002.
     * R12 readback =0x22. Select the known Linux route in one write.
     */
    write32(TTOP+0x1c,2u);
    mod32(TTOP+0x20,3u<<28,1u<<28);
    set32(TTOP+0x20,B(20));        /* gated TV0 channel */
    /* sun4i_tcon1_mode_set in mainline Linux, progressive 720p. */
    write32(TV+0x90,0u);          /* hold TCON1 off while changing mode */
    /* TCON BASIC0..2 uses X=width-1 in high16, Y=height-1 in low16,
     * unlike SUN8I_MIXER_SIZE which packs height high. */
    uint32_t tcon_size=((1280u-1u)<<16)|(720u-1u);
    write32(TV+0x94,tcon_size);
    write32(TV+0x98,tcon_size);
    write32(TV+0x9c,tcon_size);
    write32(TV+0xa0,((1980u-1u)<<16)|(260u-1u));   /* H total, backporch */
    write32(TV+0xa4,(1500u<<16)|(25u-1u)); /* Linux code: progressive V total*2 */
    write32(TV+0xa8,((40u-1u)<<16)|(5u-1u));
    /* TX6-P H6 FDT: allwinner,sun8i-r40-tcon-tv.
     * sun4i_tcon.c sun8i_r40_tv_quirks has polarity_in_ch0=TRUE.
     * R13 working Kodi snapshot TV+0x88=0x03000000, TV+0xf0=0.
     * For 720p50 H/V sync positive, write TCON0 IO_POL (NOT TCON1).
     * Linux TCON clock delay: min(vtotal-vdisplay-2,30)=28 lines
     * -> bits8:4 = 0x1c0; R13 1080p reference reads 0x800001e0.
     */
    write32(TV+0x88,B(25)|B(24)); /* H6/R40 TCON0 polarity */
    write32(TV+0x8c,0xffffffffu);  /* TCON0 pin tristate, gold */
    write32(TV+0xf0,0u);           /* R40 does not use TCON1 polarity */
    write32(TV+0xf4,0u);           /* un-tristate TV1 output */
    write32(TV+0x90,B(31)|(28u<<4)); /* 720p50 TCON1 enable and delay */
    write32(TV+0x00,B(31)|B(0));
    h6r09_trace(0x31u,read32(TV+0x90)); /* global enable, map TCON1 */
    __asm__ volatile("dsb sy":::"memory");
}
static int phy_i2c_write(uint8_t address,uint16_t value) {
    dw_write(HDMI_IH_I2CMPHY_STAT0,0xffu);
    dw_write(HDMI_PHY_I2CM_ADDRESS_ADDR,address);
    dw_write(HDMI_PHY_I2CM_DATAO_1_ADDR,(uint8_t)(value>>8));
    dw_write(HDMI_PHY_I2CM_DATAO_0_ADDR,(uint8_t)value);
    dw_write(HDMI_PHY_I2CM_OPERATION_ADDR,0x10u); /* U-Boot PHYi2c WRITE */
    h6r09_trace(0x5bu,((uint32_t)address<<24) |
        ((uint32_t)dw_read(HDMI_PHY_I2CM_INT_ADDR)<<16) |
        ((uint32_t)dw_read(HDMI_PHY_I2CM_CTLINT_ADDR)<<8) |
        (uint32_t)dw_read(HDMI_PHY_I2CM_SOFTRSTZ_ADDR));
    uint64_t t=ticks();
    uint64_t f=tickrate();
    uint64_t end=t+(f/1000u)*100u;
    do {
        uint8_t v=dw_read(HDMI_IH_I2CMPHY_STAT0);
        if(v&0x03u){
            h6r09_trace(0x61u,((uint32_t)address<<16)|((uint32_t)v<<8)|
                (uint32_t)dw_read(HDMI_PHY_I2CM_SOFTRSTZ_ADDR));
            dw_write(HDMI_IH_I2CMPHY_STAT0,v);
            /* DW HDMI: bit1(0x02)=I2CMPHYDONE, bit0(0x01)=ERROR.
             * R09-R12 wrongly treated successful DONE as a NACK.
             * See upstream dw-hdmi.h and real R12 0x00060201.
             */
            return frf_h6_phy_i2c_success(v);
        }
    }while((int64_t)(ticks()-end)<0);
    /* Save raw completion flags to distinguish timeout from error. */
    h6r09_trace(0xe6u,((uint32_t)address<<16)|
         ((uint32_t)dw_read(HDMI_IH_I2CMPHY_STAT0)<<8)|
         (uint32_t)dw_read(HDMI_PHY_I2CM_SOFTRSTZ_ADDR));
    return 0;
}
static int phy_gen2(unsigned variant) {
    /* H6 variant specific PHY init (sun8i_hdmi_phy.c):
     * REXT[31]=1; high16=0x80c0. No H3 analogue register writes.
     * Configure Synopsys Gen2 analog PHY with the *released H6*
     * Linux 74.25MHz mpll/term/current values. */
    /* Variant 0: released Linux H6 PHY init, DBG_CTRL unchanged.
     * Variant 1: diagnostic only - apply Linux sun8i_a83t_hdmi_phy_init
     * address bits to H6 PHY_DBG_CTRL [23:16], matching DW slave 0x69.
     * Linux H6 does NOT do this; experiment is intentionally isolated.
     */
    h6r09_trace(0x71u,read32(PHY+0x00));
    if(variant==1u) {
        mod32(PHY+0x00,0x00ff0000u,0x00690000u);
        h6r09_trace(0x72u,read32(PHY+0x00));
    }
    mod32(PHY+0x04,B(31),B(31));
    mod32(PHY+0x04,0xffff0000u,0x80c00000u);
    dw_mod(HDMI_PHY_CONF0,0x02u,0x02u); /* GEN2 SELDATAENPOL, Linux */
    dw_mod(HDMI_PHY_CONF0,0x01u,0u);    /* PHY interface select, Linux */
    dw_mod(HDMI_PHY_CONF0,0x08u,0u); /* TXPWRON off: GEN2_TXPWRON bit3 */
    dw_mod(HDMI_PHY_CONF0,0x10u,0x10u); /* PDDQ on */
    dw_write(HDMI_MC_PHYRSTZ,1u);
    dw_write(HDMI_MC_PHYRSTZ,0u);
    dw_write(HDMI_MC_HEACPHY_RST,1u);
    dw_mod(HDMI_PHY_TST0,0x20u,0x20u);
    dw_write(HDMI_PHY_I2CM_SLAVE_ADDR,0x69u);
    dw_mod(HDMI_PHY_TST0,0x20u,0u);
    /* H6 Linux MPLL thresholds: 74.25 lies in <=92MHz, 8bpc. */
    const struct {uint8_t addr;uint16_t val;} i2c[]={
        {0x06u,0x0072u}, /* OPMODE_PLLCFG (Linux H6 92MHz) */
        {0x15u,0x0001u}, /* GMPCTRL: Linux H6 92MHz 8bpc gmp (R51; was 10bpc cpce) */
        {0x10u,0x0013u}, /* 74.25MHz H6 PHY current, Linux cur_ctr[] 8bpc */
        {0x13u,0x0000u}, /* PLLPHBYCTRL */
        {0x17u,0x0006u}, /* PLLCLKBISTPHASE */
        {0x19u,0x0006u}, /* TXTERM H6 @74.25 MHz */
        {0x09u,0x8009u}, /* CKSYMTXCTRL H6 @74.25 MHz */
        {0x0eu,0x022du}, /* VLEVCTRL H6 @74.25 MHz */
        {0x05u,0x8000u}  /* CKCALCTRL */
    };
    for(unsigned i=0;i<sizeof(i2c)/sizeof(i2c[0]);i++) {
        if(!phy_i2c_write(i2c[i].addr,i2c[i].val))
        {h6r09_trace(0xe4u,(uint32_t)i);log("H6R14: PHY I2C error/timeout\r\n");return 4;}
        h6r09_trace(0x40u+(uint32_t)i,((uint32_t)i2c[i].addr<<16)|i2c[i].val);
    }
    /* DWC GEN2 path: Linux dw_hdmi_phy_power_on() uses GEN2_TXPWRON
     * bit3 and clears GEN2_PDDQ bit4. Do NOT drive the GEN1 PDZ bit7
     * or ENTMD bit6. The R13 functioning Kodi HW read PHY_CONF0=0x2e.
     * 0x2e = SPARE bit5 + TXPWRON bit3 + SVSRET bit2 + DATAENPOL bit1.
     */
    dw_mod(HDMI_PHY_CONF0,0xc1u,0u); /* no GEN1 PDZ/ENTMDS/DIPIF */
    dw_mod(HDMI_PHY_CONF0,0x2eu,0x2eu); /* GEN2 valid H6 PHY bits */
    dw_mod(HDMI_PHY_CONF0,0x10u,0u); /* GEN2 PDDQ off */
    h6r09_trace(0x68u,dw_read(HDMI_PHY_CONF0));
    h6r09_trace(0x69u,dw_read(HDMI_PHY_STAT0));
    uint64_t end=ticks()+tickrate()/20u;
    while((int64_t)(ticks()-end)<0)
        if((dw_read(HDMI_PHY_STAT0)&1u)!=0u)return 0;
    h6r09_trace(0xe5u,dw_read(HDMI_PHY_STAT0));
    log("H6R14: HDMI PHY lock unavailable\r\n");
    return 5;
}
static void dw16(unsigned lo,unsigned hi,uint16_t val){
    dw_write(lo,(uint8_t)val);
    dw_write(hi,(uint8_t)(val>>8));
}
static int h6_dw_hdmi(unsigned variant){
    /* 1-byte HDMI core accesses, per H6 DTB reg-io-width=<1>. */
    /* Establish RGB888/DVI first; no CEC/HDCP, no audio. */
    dw_write(HDMI_IH_MUTE,0x03u);
    dw_write(HDMI_FC_INVIDCONF,0x40u|0x20u|0x10u); /* 720p+ positive sync DVI */
    dw16(HDMI_FC_INHACTV0,HDMI_FC_INHACTV1,1280u);
    dw16(HDMI_FC_INVACTV0,HDMI_FC_INVACTV1,720u);
    dw16(HDMI_FC_INHBLANK0,HDMI_FC_INHBLANK1,700u);
    dw_write(HDMI_FC_INVBLANK,30u);
    dw16(HDMI_FC_HSYNCINDELAY0,HDMI_FC_HSYNCINDELAY1,440u);
    dw_write(HDMI_FC_VSYNCINDELAY,5u);
    dw16(HDMI_FC_HSYNCINWIDTH0,HDMI_FC_HSYNCINWIDTH1,40u);
    dw_write(HDMI_FC_VSYNCINWIDTH,5u);
    dw_write(HDMI_FC_CTRLDUR,12u);
    dw_write(HDMI_FC_EXCTRLDUR,32u);
    dw_write(HDMI_FC_EXCTRLSPAC,1u);
    dw_write(HDMI_FC_CH0PREAM,0x0bu);
    dw_write(HDMI_FC_CH1PREAM,0x16u);
    dw_write(HDMI_FC_CH2PREAM,0x21u);
    dw_write(HDMI_MC_FLOWCTRL,0u);
    dw_write(HDMI_TX_INVID0,0x01u);
    dw_write(HDMI_TX_INSTUFFING,0x07u);
    dw_write(HDMI_VP_PR_CD,0u);
    dw_write(HDMI_VP_REMAP,0u);
    dw_write(HDMI_VP_STUFF,0x27u);
    dw_write(HDMI_VP_CONF,0x47u);
    /* Gate all clocks except pixel and TMDS */
    dw_write(HDMI_MC_CLKDIS,0x7cu);
    h6r09_trace(0x50u,dw_read(HDMI_DESIGN_ID));
    /* Upstream Synopsys dw-hdmi.c dw_hdmi_i2c_init() configures these
     * PHY I2C completion and error polarities at controller probe.
     * R10 omitted both, before initiating its first PHY I2C write.
     * These are controller registers, NOT external monitor DDC I2C. */
    dw_write(HDMI_PHY_I2CM_INT_ADDR,HDMI_PHY_I2CM_INT_ADDR_DONE_POL);
    dw_write(HDMI_PHY_I2CM_CTLINT_ADDR,
        HDMI_PHY_I2CM_CTLINT_ADDR_NAC_POL |
        HDMI_PHY_I2CM_CTLINT_ADDR_ARBITRATION_POL);
    h6r09_trace(0x5au,
        ((uint32_t)dw_read(HDMI_PHY_I2CM_INT_ADDR)<<16) |
        (uint32_t)dw_read(HDMI_PHY_I2CM_CTLINT_ADDR));
    int ret=phy_gen2(variant);
    if(!ret)ret=phy_gen2(variant);  /* PHY spec: run the init sequence twice */
    dw_write(HDMI_MC_SWRSTZ,0xfeu);
    for(unsigned i=0;i<4u;i++)dw_write(HDMI_FC_INVIDCONF,0x70u);
    h6r09_trace(0x6au,((uint32_t)dw_read(HDMI_PHY_CONF0)<<24)|
                  ((uint32_t)dw_read(HDMI_PHY_STAT0)<<16)|
                  ((uint32_t)dw_read(HDMI_MC_CLKDIS)<<8)|
                  (uint32_t)dw_read(HDMI_FC_INVIDCONF));
    return ret;
}
int h6_video_start_mode(uint32_t physical_fb,unsigned variant) {
    if(physical_fb<0x40000000u || physical_fb>0xffc00000u ||
       (physical_fb&0xfffu))return 10;
    if(!frf_video_timing_valid(&frf_h6_cta_720p50))return 11;
    h6r09_trace(0x01u,physical_fb);
    int e=h6_display_clocks();
    if(e)return 20+e;
    log("H6R14: PLL and display clocks enabled\r\n");
    h6_de3_mixer(physical_fb);
    h6_tcon720();
    log("H6R14: DE3 mixer/TCON configured\r\n");
    h6r09_trace(0x32u,read32(TTOP+0x20));
    e=h6_dw_hdmi(variant);
    if(e)return 30+e;
    /* R51 link test: encoder-generated red, independent of DE3/TCON pixel data. */
    dw_write(0x1219u,0x00u); dw_write(0x121au,0x00u); dw_write(0x121bu,0xffu); /* B,G,R */
    dw_write(0x1200u,0x01u);          /* FC_DBGFORCE.forcevideo */
    delay_us(4000000u);
    dw_write(0x1200u,0x00u);
    delay_us(4000000u);               /* framebuffer colour bars */
    write32(0x07020410UL,0x14afu);    /* reload R_WDOG after the test */
    log("H6R14: HDMI locked, monitor should show 720p50 colour bars\r\n");
    return 0;
}

int h6_video_start(uint32_t physical_fb){
    return h6_video_start_mode(physical_fb,0u);
}
