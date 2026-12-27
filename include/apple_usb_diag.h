/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef _APPLE_USB_DIAG_H
#define _APPLE_USB_DIAG_H

#include <linux/types.h>

struct udevice;

#if IS_ENABLED(CONFIG_APPLE_USB_DIAG)
/* The last step of a port's probe that ran, and what it returned */
void apple_usb_diag_step(struct udevice *dev, const char *step, int ret);
/* A root port saw a connection; ret is what its enumeration returned */
void apple_usb_diag_connect(struct udevice *hub, int port, uint status,
			    uint change, int ret);
/* After the core's reset, before the host role */
void apple_usb_diag_core_ready(struct udevice *dev, void __iomem *hccr);
#else
static inline void apple_usb_diag_step(struct udevice *dev, const char *step,
				       int ret) {}
static inline void apple_usb_diag_connect(struct udevice *hub, int port,
					  uint status, uint change, int ret) {}
static inline void apple_usb_diag_core_ready(struct udevice *dev,
					     void __iomem *hccr) {}
#endif

#endif
