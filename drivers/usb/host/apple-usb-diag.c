// SPDX-License-Identifier: GPL-2.0+
/*
 * Test aid for the USB-C hosts of the M4 Pro and M4 Max: tells in one boot
 * whether waking the port controllers makes a port see its device. The
 * results are in the environment variables u126_*, saved to uboot.env.
 *
 * Pass 1 is the first "usb start", with the wake. If it finds a device, pass 2
 * puts the controllers back to sleep, as the stage before U-Boot does, and
 * starts USB without waking them. Pass 3 starts it with the wake again. If
 * pass 1 finds nothing, pass 2 is a second start with the wake, and the last.
 *
 * Not for merging.
 */

#include <apple_sn201202x.h>
#include <apple_usb_diag.h>
#include <command.h>
#include <dm.h>
#include <env.h>
#include <event.h>
#include <time.h>
#include <usb.h>
#include <version_string.h>
#include <vsprintf.h>
#include <dm/device-internal.h>
#include <dm/uclass-internal.h>
#include <usb/xhci.h>

#define DIAG_PORTS	4

static struct {
	uint id;		/* 0x382280000 is port 382 */
	int wake;		/* what waking the port controller returned */
	int plug;		/* a partner was there right after the wake */
	ulong wake_ms;
	ulong attach_ms;
	ulong phy_ms;
} ports[DIAG_PORTS];
static int pass = 1;
static bool leave_asleep;
static int plug_first = -1;
static ulong wake_ms;

static bool diag_machine(void)
{
	return of_machine_is_compatible("apple,t6040") ||
	       of_machine_is_compatible("apple,t6041");
}

static int diag_port(struct udevice *dev)
{
	uint id = dev_read_addr(dev) >> 24;
	int i;

	for (i = 0; i < DIAG_PORTS; i++) {
		if (!ports[i].id)
			ports[i].id = id;
		if (ports[i].id == id)
			return i;
	}

	return -1;
}

bool apple_usb_diag_leave_asleep(void)
{
	return leave_asleep;
}

void apple_usb_diag_awake(int plug)
{
	plug_first = plug;
	wake_ms = get_timer(0);
}

void apple_usb_diag_wake(struct udevice *dev, int ret)
{
	int i = diag_port(dev);

	if (i < 0)
		return;
	ports[i].wake = ret;
	ports[i].plug = plug_first;
	ports[i].wake_ms = wake_ms;
	ports[i].attach_ms = get_timer(0);
	plug_first = -1;
	wake_ms = 0;
}

void apple_usb_diag_phy(struct udevice *dev)
{
	int i = diag_port(dev);

	if (i >= 0)
		ports[i].phy_ms = get_timer(0);
}

/* Returns whether a device was found at one of the ports, and in *found at which. */
static bool diag_report(int *found)
{
	struct udevice *dev, *hub, *child;
	struct usb_device *udev;
	struct xhci_ctrl *ctrl;
	struct uclass *uc;
	char name[24], val[200];
	bool any = false;
	int i, len;

	if (uclass_get(UCLASS_USB, &uc))
		return false;
	uclass_foreach_dev(dev, uc) {
		if (!device_is_compatible(dev, "apple,t6040-dwc3"))
			continue;
		i = diag_port(dev);
		if (i < 0)
			continue;
		len = snprintf(val, sizeof(val), "wake=%d plug=%d awake=%lu attach=%lu phy=%lu",
			       ports[i].wake, ports[i].plug, ports[i].wake_ms,
			       ports[i].attach_ms, ports[i].phy_ms);
		if (!device_active(dev)) {
			snprintf(val + len, sizeof(val) - len, " port=failed");
		} else {
			ctrl = dev_get_priv(dev);
			len += snprintf(val + len, sizeof(val) - len, " p1=%x dev=",
					xhci_readl(&ctrl->hcor->portregs[0].or_portsc));
			device_find_first_child(dev, &hub);
			child = NULL;
			if (hub)
				device_find_first_child(hub, &child);
			udev = child && device_active(child) ?
				dev_get_parent_priv(child) : NULL;
			if (udev) {
				snprintf(val + len, sizeof(val) - len, "%04x:%04x",
					 le16_to_cpu(udev->descriptor.idVendor),
					 le16_to_cpu(udev->descriptor.idProduct));
				any = true;
				*found = i;
			} else {
				snprintf(val + len, sizeof(val) - len, "none");
			}
		}
		snprintf(name, sizeof(name), "u126_%d_%x", pass, ports[i].id);
		env_set(name, val);
		printf("%s=%s\n", name, val);
	}

	return any;
}

/* next: what runs after this save, so a hang there can be told */
static void diag_save(const char *next)
{
	env_set("u126_next", next);
	env_save();
}

/* Puts every controller to sleep, or asks whether all of them still are. */
static bool diag_hpms(int (*fn)(struct udevice *dev))
{
	struct udevice *dev;
	struct uclass *uc;
	bool all = true;
	int seen = 0;

	if (uclass_get(UCLASS_MISC, &uc))
		return false;
	uclass_foreach_dev(dev, uc) {
		if (!device_is_compatible(dev, "apple,sn201202x") || !device_active(dev))
			continue;
		seen++;
		if (fn(dev))
			all = false;
	}

	return seen && all;
}

static void diag_restart(bool asleep)
{
	int i;

	pass++;
	leave_asleep = asleep;
	for (i = 0; i < DIAG_PORTS; i++) {
		ports[i].wake = -1;
		ports[i].plug = -1;
		ports[i].wake_ms = 0;
		ports[i].attach_ms = 0;
		ports[i].phy_ms = 0;
	}
	run_command("usb reset", 0);
}

static const char *diag_verdict(void)
{
	int wake[DIAG_PORTS], port = 0, i;
	bool slept, second, third;

	if (!diag_report(&port)) {
		diag_save("second start");
		for (i = 0; i < DIAG_PORTS; i++)
			wake[i] = ports[i].wake;
		diag_restart(false);
		if (!diag_report(&port))
			return "unclear, no device";
		/* The first start did not get to see it attach: it came later. */
		return wake[port] == APPLE_SN201202X_ATTACHED ? "second start" : "time";
	}

	diag_save("sleep");
	slept = diag_hpms(apple_sn201202x_diag_sleep);
	diag_restart(true);
	second = diag_report(&port);
	diag_save("check sleep");
	slept = diag_hpms(apple_sn201202x_diag_asleep) && slept;
	env_set("u126_slept", slept ? "yes" : "no");
	diag_save("wake");
	diag_restart(false);
	third = diag_report(&port);
	if (!slept || !third)
		return "unclear";

	return second ? "time" : "wake";
}

static int diag_run(void)
{
	if (!diag_machine())
		return 0;

	env_set("u126_build", version_string);
	env_set("u126_verdict", "none yet");
	env_set("u126_verdict", diag_verdict());
	diag_save("done");

	return 0;
}

EVENT_SPY_SIMPLE(EVT_POST_PREBOOT, diag_run);
