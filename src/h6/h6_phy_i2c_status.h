/* SPDX-License-Identifier: MIT
 * H6 Synopsys DesignWare HDMI PHY I2C completion register.
 * Linux dw-hdmi.h:
 * HDMI_IH_MUTE_I2CMPHY_STAT0_I2CMPHYDONE  = 0x2
 * HDMI_IH_MUTE_I2CMPHY_STAT0_I2CMPHYERROR = 0x1
 * R12 real board stage 0x61 val 0x00060201 -> 0x02 DONE.
 */
#ifndef FRF_H6_PHY_I2C_STATUS_H
#define FRF_H6_PHY_I2C_STATUS_H
#include <stdint.h>
static inline int frf_h6_phy_i2c_success(uint8_t s) {
    return (s & 0x03u) == 0x02u;
}
static inline int frf_h6_phy_i2c_error(uint8_t s) {
    return (s & 0x01u) != 0;
}
static inline int frf_h6_phy_i2c_complete(uint8_t s) {
    return (s & 0x03u) != 0;
}
#endif
