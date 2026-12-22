#ifndef H6_MMC_H
#define H6_MMC_H
#include <stdint.h>
int h6_mmc_init(void);
int h6_mmc_read(uint32_t lba,unsigned n,void *dst);
#ifndef H6_MMC_HOSTTEST
static inline uint32_t fifo_read(uintptr_t a){ return *(volatile uint32_t*)a; } /* byte stream: no swap */
#endif
#endif
