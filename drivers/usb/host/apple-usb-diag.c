// SPDX-License-Identifier: GPL-2.0+
/*
 * Test aid for the USB-C hosts of the M4 Pro and M4 Max: tells in one boot
 * which part of a second "usb start" makes a port see its device. The results
 * are in the environment variables u126_*, saved to uboot.env.
 *
 * The first "usb start" wakes the port controllers and then waits before it
 * starts the PHY of a port with a partner. If that finds no device, the parts
 * of a second start follow one by one, with a look at the port after each. A
 * full second start ends the test.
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
#include <asm/unaligned.h>
#include <linux/delay.h>
#include <linux/string.h>
#include <usb/xhci.h>

#define DIAG_PORTS	4
#define DIAG_WAIT_MS	3000	/* from the wake to the first start of the PHY */
#define DIAG_LOOK_MS	3000	/* at the port, after each step */
#define DIAG_OFF_MS	500

static struct {
	uint id;		/* 0x382280000 is port 382 */
	int wake;		/* what waking the port controller returned */
	ulong wake_ms;
	ulong phy_ms;
} ports[DIAG_PORTS];
static int pass = 1;
static char hpm_log[240];
static char step_log[320];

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

static void diag_log(char *log, size_t size, const char *fmt, ...)
{
	size_t len = strlen(log);
	va_list args;

	va_start(args, fmt);
	vsnprintf(log + len, size - len, fmt, args);
	va_end(args);
}

/*
 * Wait before the first start of the PHY. The port controller is only read: a
 * change of its state in this time would tell what the start has to wait for.
 */
static void diag_wait(struct udevice *hpm, uint id)
{
	u8 last[APPLE_SN201202X_DIAG_LEN] = {}, now[APPLE_SN201202X_DIAG_LEN];
	ulong start = get_timer(0);
	int ret, old = 1;

	diag_log(hpm_log, sizeof(hpm_log), "%x", id);
	do {
		memset(now, 0, sizeof(now));
		ret = apple_sn201202x_diag_state(hpm, now);
		if (ret != old || memcmp(now, last, sizeof(now)))
			diag_log(hpm_log, sizeof(hpm_log), " %lu:%d,%08x,%04x,%08x",
				 get_timer(start), ret, get_unaligned_le32(now),
				 get_unaligned_le16(now + 4),
				 get_unaligned_le32(now + 6));
		old = ret;
		memcpy(last, now, sizeof(now));
		mdelay(20);
	} while (get_timer(start) < DIAG_WAIT_MS);
}

void apple_usb_diag_wake(struct udevice *dev, struct udevice *hpm, int ret)
{
	int i = diag_port(dev);

	if (!diag_machine() || i < 0)
		return;
	ports[i].wake = ret;
	ports[i].wake_ms = get_timer(0);
	if (pass == 1 && ret == APPLE_SN201202X_ATTACHED)
		diag_wait(hpm, ports[i].id);
	ports[i].phy_ms = get_timer(0);
}

/* Whether a device was found; *watch: the first port with a partner, but no device */
static bool diag_report(struct udevice **watch)
{
	struct udevice *dev, *hub, *child;
	struct usb_device *udev;
	struct xhci_ctrl *ctrl;
	struct uclass *uc;
	char name[24], val[160];
	bool any = false;
	int i;

	*watch = NULL;
	if (uclass_get(UCLASS_USB, &uc))
		return false;
	uclass_foreach_dev(dev, uc) {
		if (!device_is_compatible(dev, "apple,t6040-dwc3"))
			continue;
		i = diag_port(dev);
		if (i < 0)
			continue;
		*val = '\0';
		diag_log(val, sizeof(val), "wake=%d awake=%lu phy=%lu",
			 ports[i].wake, ports[i].wake_ms, ports[i].phy_ms);
		if (!device_active(dev)) {
			diag_log(val, sizeof(val), " port=failed");
		} else {
			ctrl = dev_get_priv(dev);
			diag_log(val, sizeof(val), " p1=%x at=%lu dev=",
				 xhci_readl(&ctrl->hcor->portregs[0].or_portsc),
				 get_timer(0));
			device_find_first_child(dev, &hub);
			child = NULL;
			if (hub)
				device_find_first_child(hub, &child);
			udev = child && device_active(child) ?
				dev_get_parent_priv(child) : NULL;
			if (udev) {
				diag_log(val, sizeof(val), "%04x:%04x",
					 le16_to_cpu(udev->descriptor.idVendor),
					 le16_to_cpu(udev->descriptor.idProduct));
				any = true;
			} else {
				diag_log(val, sizeof(val), "none");
				if (!*watch && ports[i].wake == APPLE_SN201202X_ATTACHED)
					*watch = dev;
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

static u32 diag_portsc(struct udevice *dev, u32 clear, u32 set)
{
	struct xhci_ctrl *ctrl = dev_get_priv(dev);
	volatile u32 *portsc = &ctrl->hcor->portregs[0].or_portsc;
	u32 val = xhci_readl(portsc);

	/* Neutral: neither disables the port nor clears a change bit. */
	if (clear || set)
		xhci_writel(portsc, (val & (XHCI_PORT_RO | XHCI_PORT_RWS) & ~clear) | set);

	return xhci_readl(portsc);
}

static int diag_nothing(struct udevice *dev)
{
	return 0;
}

/* 1: the port has no power switch of its own, and the step did nothing */
static int diag_power(struct udevice *dev)
{
	int ret;

	diag_portsc(dev, PORT_POWER, 0);
	mdelay(DIAG_OFF_MS);
	ret = !!(diag_portsc(dev, 0, 0) & PORT_POWER);
	diag_portsc(dev, 0, PORT_POWER);

	return ret;
}

static int diag_controller(struct udevice *dev)
{
	int ret = apple_xhci_diag_restart(dev);

	if (!ret)
		diag_portsc(dev, 0, PORT_POWER);

	return ret;
}

static int diag_phy(struct udevice *dev)
{
	return apple_xhci_diag_phy(dev, 0);
}

static int diag_phy_off(struct udevice *dev)
{
	return apple_xhci_diag_phy(dev, DIAG_OFF_MS);
}

/*
 * Every step is a part of a second start. The controller comes before the PHY,
 * as only the PHY steps take a clock from a running controller: should that
 * hang, the steps up to there are saved.
 */
static const struct {
	const char *name;
	int (*fn)(struct udevice *dev);
} steps[] = {
	{ "look", diag_nothing },
	{ "port power", diag_power },
	{ "controller", diag_controller },
	{ "phy", diag_phy },
	{ "phy off longer", diag_phy_off },
};

/* Milliseconds until the port reports a connection, or -1 */
static int diag_look(struct udevice *dev, u32 *portsc)
{
	ulong start = get_timer(0);

	do {
		*portsc = diag_portsc(dev, 0, 0);
		if (*portsc & PORT_CONNECT)
			return get_timer(start);
		mdelay(1);
	} while (get_timer(start) < DIAG_LOOK_MS);

	return -1;
}

/* The first step after which the port reports a connection, or what else came out */
static const char *diag_steps(struct udevice *dev, bool *found)
{
	int i, ret, seen;
	u32 portsc;

	for (i = 0; i < ARRAY_SIZE(steps); i++) {
		diag_save(steps[i].name);
		ret = steps[i].fn(dev);
		/* Do not look at a port whose PHY or controller may be off. */
		if (ret < 0) {
			diag_log(step_log, sizeof(step_log), "%s: ret=%d failed; ",
				 steps[i].name, ret);
			env_set("u126_steps", step_log);
			return "unclear, a step failed";
		}
		seen = diag_look(dev, &portsc);
		diag_log(step_log, sizeof(step_log), "%s: ret=%d seen=%d p1=%x; ",
			 steps[i].name, ret, seen, portsc);
		env_set("u126_steps", step_log);
		if (seen >= 0) {
			*found = true;
			return steps[i].name;
		}
	}

	return "only the full second start";
}

static const char *diag_verdict(void)
{
	struct udevice *watch;
	const char *verdict;
	bool found = false;
	int i;

	if (diag_report(&watch))
		return "time before the first start";
	if (!watch)
		return "unclear, no partner";

	verdict = diag_steps(watch, &found);
	if (found)
		env_set("u126_verdict", verdict);

	/* The full second start, which found the device on the J575c */
	diag_save("second start");
	pass++;
	for (i = 0; i < DIAG_PORTS; i++) {
		ports[i].wake = -1;
		ports[i].wake_ms = 0;
		ports[i].phy_ms = 0;
	}
	run_command("usb reset", 0);
	if (!diag_report(&watch) && !found)
		return "unclear, no device";

	return verdict;
}

static int diag_run(void)
{
	if (!diag_machine())
		return 0;

	env_set("u126_build", version_string);
	env_set("u126_verdict", "none yet");
	env_set("u126_hpm", hpm_log);
	env_set("u126_steps", "none");
	env_set("u126_verdict", diag_verdict());
	diag_save("done");

	return 0;
}

EVENT_SPY_SIMPLE(EVT_POST_PREBOOT, diag_run);
