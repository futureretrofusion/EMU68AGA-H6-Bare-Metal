#ifndef H6_AUDIO_H
#define H6_AUDIO_H
#include <stdint.h>
#include "aga/chipset.h"
void h6_audio_init(void);          /* CPU0, before the other cores start */
void h6_audio_line(aga_t *core);   /* chipset core, once per scanline, lock held */
unsigned h6_audio_hdmi(void);
extern int h6_audio_state;         /* 0 off, 1 playing, <0 error */
extern uint32_t h6_audio_resyncs;
#endif
