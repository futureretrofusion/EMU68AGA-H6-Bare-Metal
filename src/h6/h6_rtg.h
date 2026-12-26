#ifndef H6_RTG_H
#define H6_RTG_H
#include <stdint.h>
extern int h6_rtg_present;          /* board memory mapped: VideoCore.card in the ROM will find it */
void h6_rtg_init(void);             /* CPU0, before the other cores start */
void h6_rtg_reset(void);            /* 68k RESET: back to the native display */
int  h6_rtg_active(void);           /* Picasso96 owns the screen */
int  h6_rtg_service(uint64_t now,uint64_t freq); /* video core: draws what changed, at most 60 times a second */
#endif
