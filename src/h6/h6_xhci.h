#ifndef H6_XHCI_H
#define H6_XHCI_H
#include <stdint.h>
/* Transport only: enumeration, HID and gamepads stay in h6_ohci_hid.c / h6_pad.c. */
void     xhc_prepare(void);                                  /* CPU0: memory, before the other cores start */
int      xhc_h6_power(void);                                 /* H6 clocks, USB3 PHY, DWC3 core in host mode: 0 = ready */
int      xhc_start(uintptr_t base);                          /* 0 = running */
unsigned xhc_ports(void);
int      xhc_changed(void);                                  /* a port saw a plug or unplug since the last call */
int      xhc_port_open(unsigned port);                       /* reset port, address device: slot, 0 = empty, <0 = error */
void     xhc_close_all(void);
int      xhc_mps0(unsigned slot,unsigned mps);
int      xhc_control(unsigned slot,uint8_t rt,uint8_t rq,uint16_t val,uint16_t idx,uint16_t len,volatile uint8_t *data);
int      xhc_ep_open(unsigned slot,unsigned epaddr,unsigned mps,unsigned interval);  /* handle or -1 */
int      xhc_in(int handle,uint8_t *data,unsigned max);      /* bytes received, 0 = nothing new */
int      xhc_out(int handle,const uint8_t *data,unsigned len);
int      xhc_dead(void);
#endif
