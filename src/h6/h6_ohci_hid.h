/* SPDX-License-Identifier: MIT */
#ifndef H6_OHCI_HID_H
#define H6_OHCI_HID_H
#include <stdint.h>
void h6_usb_prepare(void); /* CPU0: memory and mappings */
void h6_usb_start(void);   /* USB core: clocks, PHY, controllers */
void h6_usb_poll(void);
int h6_usb_mouse(uint8_t report[4]);
int h6_usb_key_peek(void);
void h6_usb_key_drop(void);
void h6_usb_status(char *out,unsigned n);
extern unsigned h6_usb_reports;
void h6_usb_diag(unsigned line,char *out);   /* out: 32 bytes */
#endif
