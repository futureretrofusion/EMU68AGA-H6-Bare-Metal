/* Allwinner H6 read-only EHCI/OHCI USB host diagnostic.
 * Source: H6 board DTB and generic EHCI/OHCI register specifications.
 * No PHY, VBUS, CCU, DMA, controller reset or device configuration writes.
 * Big-endian Emu68 accesses little-endian H6 registers via rd32le().
 */
#include <stdint.h>
#include "support.h"

#define H6_USB0_EHCI UINT32_C(0x05101000)
#define H6_USB0_OHCI UINT32_C(0x05101400)
#define H6_USB3_EHCI UINT32_C(0x05311000)
#define H6_USB3_OHCI UINT32_C(0x05311400)
#define H6_USB_PHY_CTL UINT32_C(0x05100400)
#define H6_USB_CLK0 UINT32_C(0x03001a70)

static int probe_pair(unsigned n, uintptr_t ehci, uintptr_t ohci)
{
    const uint32_t cap=rd32le(ehci);
    const uint32_t params=rd32le(ehci + 4);
    const uint32_t op=rd32le(ohci);
    const unsigned caplen=cap & 255u;
    const unsigned version=(cap>>16)&65535u;
    const unsigned ports=params & 15u;
    const unsigned ohci_rev=op & 255u;
    kprintf("[H6 USB%d] EHCI CAP=%08x LEN=%d VER=%04x HCS=%08x PORTS=%d\n",
            n,cap,caplen,version,params,ports);
    kprintf("[H6 USB%d] OHCI HcRevision=%08x (low8=%02x)\n",
            n,op,ohci_rev);
    if(cap==UINT32_MAX || cap==0 || op==UINT32_MAX || op==0)
    {
        kprintf("[H6 USB%d] NOT_RESPONDING: clock, PHY, mapping or reset not proven\n",n);
        return 0;
    }
    if(caplen<0x10u || caplen>0x80u || version!=0x0100u ||
       ports==0u || ohci_rev!=0x10u)
    {
        kprintf("[H6 USB%d] UNKNOWN_GEO: hardware version unexpected, no writes\n",n);
        return 0;
    }
    kprintf("[H6 USB%d] EHCI/OHCI read-only geometry looks valid\n",n);
    return 1;
}

int h6_usb_readonly_probe(void)
{
    const uint32_t clock=rd32le(H6_USB_CLK0);
    const uint32_t phy=rd32le(H6_USB_PHY_CTL);
    kprintf("[H6 USB] CCU USB0_CLK_REG(0x03001a70)=%08x\n",clock);
    kprintf("[H6 USB] PHY window(0x05100400)=%08x\n",phy);
    const int p0=probe_pair(0,H6_USB0_EHCI,H6_USB0_OHCI);
    const int p3=probe_pair(3,H6_USB3_EHCI,H6_USB3_OHCI);
    kprintf("[H6 USB] EHCI/OHCI PAIRS READY=%d/2; no USB transactions sent\n",
            p0+p3);
    kprintf("[H6 USB] Next: verified PHY clocks/reset -> DMA schedule -> HID, not ready yet\n");
    return p0+p3;
}
