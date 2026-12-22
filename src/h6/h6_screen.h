/* SPDX-License-Identifier: MIT */
#ifndef H6_SCREEN_H
#define H6_SCREEN_H
#include <stdint.h>
void h6_cpu_speed_init(void);
void h6_screen_init(void);
void h6_screen_update(const uint32_t *pixels,int woven);
void h6_screen_status(uint32_t fps10,uint32_t fast_mb,int cores,uint32_t pc);
#endif
