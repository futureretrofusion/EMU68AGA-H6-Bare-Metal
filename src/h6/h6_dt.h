#ifndef H6_DT_H
#define H6_DT_H
#include <stdint.h>
#define H6_MBOX 0x00EE0000u
void h6_dt_install(uint8_t *rom,uint32_t guest);          /* 64 KB of the $F00000 ROM */
int  h6_mbox_mmio(unsigned a,int n,uint64_t *v,int wr);   /* $EE0000 window; 1 = handled */
#endif
