/* SPDX-License-Identifier: GPL-2.0-only
 * StormAGA H6: the original private Pi5 v0.5 Kickstart+SysInfo media contract.
 * No copyrighted ROM or ADF bytes in the program.
 */
#ifndef H6_PRIVATE_MEDIA_H
#define H6_PRIVATE_MEDIA_H
#include <stdint.h>
#include <stddef.h>
#define H6_PRIVATE_HEAD 4096u
#define H6_PRIVATE_ROM_SIZE 1048576u
#define H6_PRIVATE_ADF_SIZE 901120u
#define H6_PRIVATE_TOTAL 1953792u
struct h6_private_media_view {
    const uint8_t *rom;
    const uint8_t *adf;
    uint32_t rom_size, adf_size;
};
int h6_parse_private_media(const uint8_t *buf, size_t length,
                           struct h6_private_media_view *out);
#endif
