/* SPDX-License-Identifier: MIT
 * StormAGA H6 bare-metal video HAL, independent of display controller backend.
 * Original AGA output: 800x286 @50Hz; HDMI target: CTA VIC 19, 1280x720p50.
 * Driver backends:
 *   TX6-P: native H6 DE3/TCON TOP/TCON TV/DW-HDMI + PHY (not written here)
 *   A1200: reconstruct original NAND Linux 3.10.65 sunxi-disp behaviour
 * Both share the exact 68k AGA framebuffer converter below.
 */
#ifndef FRF_STORMAGA_H6_VIDEO_H
#define FRF_STORMAGA_H6_VIDEO_H
#include <stddef.h>
#include <stdint.h>
#define FRF_H6_WIDTH 1280u
#define FRF_H6_HEIGHT 720u
#define FRF_H6_BPP 4u
#define FRF_AGA_W 800u
#define FRF_AGA_H 286u
#define FRF_H6_FRAME_BYTES (FRF_H6_WIDTH*FRF_H6_HEIGHT*FRF_H6_BPP)
typedef struct {
    uint32_t pixel_clock_hz;
    uint16_t width,height,h_front,h_sync,h_back,v_front,v_sync,v_back;
    uint8_t hdmi_vic, h_positive, v_positive;
} frf_video_timing;
typedef struct {
    uint8_t *data;  /* XRGB8888 little-endian byte order: B,G,R,X */
    uint32_t width,height,stride_bytes;
} frf_video_surface;
extern const frf_video_timing frf_h6_cta_720p50;
int frf_video_timing_valid(const frf_video_timing *mode);
int frf_video_surface_valid(const frf_video_surface *surface);
int frf_video_colorbars(frf_video_surface *surface);
int frf_video_blit_aga800_pal(frf_video_surface *surface,
                             const uint32_t *aga_xrgb, size_t src_pixels);
#endif
