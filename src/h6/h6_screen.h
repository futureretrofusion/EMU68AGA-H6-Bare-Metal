/* SPDX-License-Identifier: MIT */
#ifndef H6_SCREEN_H
#define H6_SCREEN_H
#include <stdint.h>
void h6_cpu_speed_init(void);
void h6_screen_init(void);
void h6_screen_restart(void);
void h6_screen_show(unsigned buffer);       /* RTG draws in buffer 0 */
void h6_screen_update(const uint32_t *pixels,int woven);
void h6_screen_status(uint32_t fps10,uint32_t fast_mb,int cores,uint32_t pc);
int  h6_osd_visible(void);
uint32_t h6_osd_seq(void);
void h6_osd_control(unsigned command);
void h6_osd_draw(unsigned buffer);
#endif
