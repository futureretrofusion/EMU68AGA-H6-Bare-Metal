/* SPDX-License-Identifier: MIT
 * Software path only. Never MMIO-write or assume a U-Boot framebuffer exists.
 * ARM64 big-endian Emu68 -> little-endian DE3 XRGB8888 scanout bytes.
 */
#include "stormaga_h6_video_contract.h"
const frf_video_timing frf_h6_cta_720p50={
  74250000u,1280u,720u,440u,40u,220u,5u,5u,20u,19u,1u,1u
};
int frf_video_timing_valid(const frf_video_timing *m)
{
    if(!m || !m->width || !m->height || !m->h_sync || !m->v_sync)return 0;
    uint32_t ht=(uint32_t)m->width+m->h_front+m->h_sync+m->h_back;
    uint32_t vt=(uint32_t)m->height+m->v_front+m->v_sync+m->v_back;
    if(ht>4096u || vt>4096u)return 0;
    /* 1280x720 VIC19: 1980x750 at 74.25 MHz exactly =50Hz */
    return ht==1980u && vt==750u &&
        m->width==FRF_H6_WIDTH && m->height==FRF_H6_HEIGHT &&
        m->pixel_clock_hz==74250000u && m->hdmi_vic==19u &&
        m->h_positive && m->v_positive;
}
int frf_video_surface_valid(const frf_video_surface *s)
{
    return s && s->data &&
        s->width==FRF_H6_WIDTH && s->height==FRF_H6_HEIGHT &&
        s->stride_bytes >= FRF_H6_WIDTH*FRF_H6_BPP &&
        s->stride_bytes <= FRF_H6_WIDTH*FRF_H6_BPP+4096u &&
        !(s->stride_bytes&3u);
}
static void put_xrgb(uint8_t *p,uint32_t rgb)
{
    /* Host is BE A64 Emu68; HDMI DE3 framebuffer is LE byte-oriented.
     * Never store native uint32_t directly into scanout VRAM. */
    p[0]=(uint8_t)rgb;
    p[1]=(uint8_t)(rgb>>8);
    p[2]=(uint8_t)(rgb>>16);
    p[3]=0xffu;
}
int frf_video_colorbars(frf_video_surface *s)
{
    static const uint32_t palette[8] = {
        0x00ffffffu,0x00ffff00u,0x0000ffffu,0x0000ff00u,
        0x00ff00ffu,0x00ff0000u,0x000000ffu,0x00000000u
    };
    if(!frf_video_surface_valid(s))return 0;
    for(uint32_t y=0;y<FRF_H6_HEIGHT;y++) {
        uint8_t *row=s->data+(size_t)y*s->stride_bytes;
        for(uint32_t x=0;x<FRF_H6_WIDTH;x++)
            put_xrgb(row+4u*x,palette[(x*8u)/FRF_H6_WIDTH]);
    }
    return 1;
}
int frf_video_blit_aga800_pal(frf_video_surface *s,
                             const uint32_t *src,size_t count)
{
    if(!frf_video_surface_valid(s) || !src ||
       count < (size_t)FRF_AGA_W*FRF_AGA_H) return 0;
    /* PAL image 800x286 -> 1280x572, center 74 lines top/bottom.
     * Preserve original AGA core pixels and blend nothing at edges.
     * Horizontal ratio 8:5; vertical integer 2x, no interpolation.
     * ARM64 BE input (native 0xAARRGGBB) -> DE3 LE XRGB output. */
    for(uint32_t y=0;y<FRF_H6_HEIGHT;y++) {
        uint8_t *row=s->data+(size_t)y*s->stride_bytes;
        int32_t sy=(int32_t)y-74;
        if(sy<0 || sy>=(int32_t)FRF_AGA_H*2) {
            for(uint32_t x=0;x<FRF_H6_WIDTH;x++)put_xrgb(row+x*4,0u);
            continue;
        }
        const uint32_t *srcrow=src+((uint32_t)sy/2u)*FRF_AGA_W;
        for(uint32_t x=0;x<FRF_H6_WIDTH;x++) {
            uint32_t sx=(x*5u)/8u;
            put_xrgb(row+x*4u,srcrow[sx]);
        }
    }
    return 1;
}
