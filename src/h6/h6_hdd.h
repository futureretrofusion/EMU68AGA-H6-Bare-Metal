#ifndef H6_HDD_H
#define H6_HDD_H
#include <stdint.h>
void h6_hdd_init(void);          /* CPU0, before the other cores and the 68k start */
void h6_hdd_service(void);       /* I/O core: carries out one step of a pending transfer */
int h6_hdd_busy(void);
int h6_hdd_mmio(unsigned a,int n,uint64_t *v,int wr); /* $EF0000 window; 1 = handled */
extern int h6_hdd_state;         /* 0 none, 1 ready, <0 error */
extern uint32_t h6_hdd_reads,h6_hdd_errors,h6_hdd_held;
void *h6_guest_ptr(uint32_t a,uint32_t len); /* Chip or Fast RAM address -> host pointer */
#endif
