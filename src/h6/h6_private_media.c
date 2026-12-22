/* SPDX-License-Identifier: GPL-2.0-only
 * Port of the proven Pi5 private SysInfo media header/CRC contract.
 * CRC32 is the same reflected IEEE algorithm as le_main_v204bsrfix.c.
 * Read-only, never mutates the user's ROM or ADF, no hardware accesses.
 */
#include "h6_private_media.h"

static uint32_t u32le(const uint8_t *b) {
    return (uint32_t)b[0] | ((uint32_t)b[1]<<8) |
           ((uint32_t)b[2]<<16) | ((uint32_t)b[3]<<24);
}
static uint32_t u32be(const uint8_t *b) {
    return ((uint32_t)b[0]<<24)|((uint32_t)b[1]<<16)|
           ((uint32_t)b[2]<<8)|(uint32_t)b[3];
}
static uint32_t pi5_crc32(const uint8_t *buf, uint32_t length) {
    uint32_t crc=UINT32_C(0xffffffff);
    for(uint32_t i=0;i<length;i++) {
        crc^=buf[i];
        for(unsigned b=0;b<8u;b++)
            crc=(crc>>1)^((crc&1u)?UINT32_C(0xedb88320):0u);
    }
    return crc ^ UINT32_C(0xffffffff);
}
int h6_parse_private_media(const uint8_t *buf,size_t length,
                           struct h6_private_media_view *out)
{
    static const uint8_t rom_start[8]={0x11,0x14,0x4e,0xf9,0x00,0xf8,0x00,0xd2};
    /* hard disk variant: "H6AGAHD1" + 1 MiB extended+Kickstart ROM at 0x1000, no floppy */
    static const uint8_t hd[8]={'H','6','A','G','A','H','D','1'};
    if(buf && out && length==H6_PRIVATE_HEAD+H6_PRIVATE_ROM_SIZE){
        unsigned k=0; while(k<8 && buf[k]==hd[k])k++;
        if(k<8)return 3;
        const uint8_t *r=buf+H6_PRIVATE_HEAD;
        if(u32le(buf+20)!=pi5_crc32(r,H6_PRIVATE_ROM_SIZE))return 7;
        for(unsigned i=0;i<8;i++)if(r[0x80000u+i]!=rom_start[i])return 9;
        out->rom=r; out->rom_size=H6_PRIVATE_ROM_SIZE; out->adf=NULL; out->adf_size=0; return 0;
    }
    static const uint8_t magic[8]={'F','R','F','5','A','G','A','1'};
    if(!buf || !out) return 1;
    out->rom=NULL;out->adf=NULL;out->rom_size=out->adf_size=0;
    if(length!=H6_PRIVATE_TOTAL) return 2;
    for(unsigned i=0;i<8;i++)if(buf[i]!=magic[i])return 3;
    if(u32le(buf+8)!=1u) return 4; /* version */
    uint32_t rom_off=u32le(buf+12),rom_size=u32le(buf+16),rom_crc=u32le(buf+20);
    uint32_t adf_off=u32le(buf+24),adf_size=u32le(buf+28),adf_crc=u32le(buf+32);
    if(rom_off!=H6_PRIVATE_HEAD||rom_size!=H6_PRIVATE_ROM_SIZE ||
       adf_off!=H6_PRIVATE_HEAD+H6_PRIVATE_ROM_SIZE ||
       adf_size!=H6_PRIVATE_ADF_SIZE) return 5;
#ifndef H6_TEST_VIRTIO               /* the emulator build also takes test disks */
    if(rom_crc!=UINT32_C(0x9c3ccd2e)||adf_crc!=UINT32_C(0x0df619e4))return 6;
#endif
    const uint8_t *rom=buf+rom_off,*adf=buf+adf_off;
    if(pi5_crc32(rom,rom_size)!=rom_crc)return 7;
    if(pi5_crc32(adf,adf_size)!=adf_crc)return 8;
    for(unsigned i=0;i<8;i++)if(rom[0x80000u+i]!=rom_start[i])return 9;
    if(adf[0]!='D'||adf[1]!='O'||adf[2]!='S'||adf[3]!=0)return 10;
    if(u32be(adf+880u*512u)!=2u)return 11;
    out->rom=rom;out->adf=adf;
    out->rom_size=rom_size;out->adf_size=adf_size;
    return 0;
}
