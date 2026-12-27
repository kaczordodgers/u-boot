/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef _APPLE_USB_DIAG_H
#define _APPLE_USB_DIAG_H

#include <linux/types.h>

struct udevice;

#if IS_ENABLED(CONFIG_APPLE_USB_DIAG)
/* The port's controller was woken with this result; its PHY starts next */
void apple_usb_diag_wake(struct udevice *dev, struct udevice *hpm, int ret);
#else
static inline void apple_usb_diag_wake(struct udevice *dev, struct udevice *hpm,
				       int ret) {}
#endif

/* Restart DWC3 and xHCI of a running T6040 host, but not its PHY */
int apple_xhci_diag_restart(struct udevice *dev);
/* Restart the USB2 PHY below a running T6040 host, off for off_ms in between */
int apple_xhci_diag_phy(struct udevice *dev, uint off_ms);
/* The same for the PHY's reset provider */
int apple_atcphy_diag_restart(struct udevice *dev, uint off_ms);

#endif
