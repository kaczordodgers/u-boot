/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef _APPLE_USB_DIAG_H
#define _APPLE_USB_DIAG_H

#include <linux/types.h>

struct udevice;

#if IS_ENABLED(CONFIG_APPLE_USB_DIAG)
/* This start of USB is to leave the port controllers asleep */
bool apple_usb_diag_leave_asleep(void);
/* A port controller is awake; plug: whether a partner is attached already */
void apple_usb_diag_awake(int plug);
/* The port's controller was woken and the wait for its partner is over */
void apple_usb_diag_wake(struct udevice *dev, int ret);
/* The port's PHY starts now */
void apple_usb_diag_phy(struct udevice *dev);
#else
static inline bool apple_usb_diag_leave_asleep(void) { return false; }
static inline void apple_usb_diag_awake(int plug) {}
static inline void apple_usb_diag_wake(struct udevice *dev, int ret) {}
static inline void apple_usb_diag_phy(struct udevice *dev) {}
#endif

#endif
