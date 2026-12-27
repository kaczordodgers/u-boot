// SPDX-License-Identifier: GPL-2.0+
/*
 * Test aid for the USB-C hosts of the M4 Pro and M4 Max on a Mac without a
 * serial console. What the start of each port did is kept in environment
 * variables, u126_<pass>_<port>_<what>, and saved to uboot.env.
 *
 * Pass 1 is the driver as it is. Only when it finds no USB storage: pass 2
 * reads the port controllers, takes one that is not in S0 to S0, and starts
 * USB again. Pass 3 starts USB once more with the controller settings that
 * Linux takes from the devicetree. The results so far are saved before every
 * step that has not run on such a Mac yet.
 *
 * Not for merging.
 */

#include <apple_sn201202x.h>
#include <apple_usb_diag.h>
#include <blk.h>
#include <command.h>
#include <dm.h>
#include <env.h>
#include <env_internal.h>
#include <event.h>
#include <malloc.h>
#include <reset.h>
#include <search.h>
#include <stdarg.h>
#include <time.h>
#include <usb.h>
#include <version_string.h>
#include <video.h>
#include <video_console.h>
#include <vsprintf.h>
#include <asm/io.h>
#include <dm/device-internal.h>
#include <dm/uclass-internal.h>
#include <linux/usb/dwc3.h>
#include <usb/xhci.h>

#define DIAG_PASSES	3

/* The PHY's registers, as in drivers/phy/phy-apple-atc.c */
#define USB2PHY_USBCTL		0x00
#define USB2PHY_CTL		0x04
#define USB2PHY_SIG		0x08
#define USB2PHY_MISCTUNE	0x1c
#define USB2EVT_CTL		0x00
#define USB2EVT_UTMI_CNT	0x20
#define PIPEHANDLER_OVERRIDE	0x00
#define PIPEHANDLER_MUX_CTRL	0x0c
#define PIPEHANDLER_AON_GEN	0x1c
#define PIPEHANDLER_NONSELECTED	0x20
#define PIPEHANDLER_USB2_CONFIG	0x44

/* The DART's registers, as in drivers/iommu/apple_dart.c */
#define DART_ERROR		0x0100
#define DART_ERROR_ADDR_LO	0x0170
#define DART_ERROR_ADDR_HI	0x0174
#define DART_TCR		0x1000

static int pass = 1;

static bool diag_is_ours(struct udevice *dev)
{
	return device_is_compatible(dev, "apple,t6040-dwc3");
}

/* 0x382280000 is port 382 */
static uint diag_port(struct udevice *dev)
{
	return dev_read_addr(dev) >> 24;
}

static void diag_set(const char *who, const char *what, const char *fmt, ...)
{
	char name[40], val[320];
	va_list args;

	snprintf(name, sizeof(name), "u126_%d_%s_%s", pass, who, what);
	va_start(args, fmt);
	vsnprintf(val, sizeof(val), fmt, args);
	va_end(args);
	env_set(name, val);
	printf("%s=%s\n", name, val);
}

static void diag_set_port(struct udevice *dev, const char *what, const char *val)
{
	char who[12];

	snprintf(who, sizeof(who), "%x", diag_port(dev));
	diag_set(who, what, "%s", val);
}

/*
 * Only for a PHY whose reset provider is active: its power domain is on. The
 * event bank is read only once the driver itself has used it.
 */
static void diag_phy(struct udevice *dev, const char *what, bool started)
{
	struct ofnode_phandle_args args;
	void __iomem *phy, *evt, *pipe;
	struct udevice *rst;
	char val[256];

	if (dev_read_phandle_with_args(dev, "resets", "#reset-cells", 0, 0, &args) ||
	    uclass_find_device_by_ofnode(UCLASS_RESET, args.node, &rst) ||
	    !device_active(rst))
		return;
	phy = dev_read_addr_name_ptr(rst, "bank0");
	evt = dev_read_addr_name_ptr(rst, "bank1");
	pipe = dev_read_addr_name_ptr(rst, "pipehandler");
	if (!phy || !evt || !pipe)
		return;

	snprintf(val, sizeof(val),
		 "usbctl=%x ctl=%x sig=%x tune=%x evt=%x utmi=%x over=%x mux=%x aon=%x nonsel=%x cfg=%x",
		 readl(phy + USB2PHY_USBCTL), readl(phy + USB2PHY_CTL),
		 readl(phy + USB2PHY_SIG), readl(phy + USB2PHY_MISCTUNE),
		 started ? readl(evt + USB2EVT_CTL) : 0,
		 started ? readl(evt + USB2EVT_UTMI_CNT) : 0,
		 readl(pipe + PIPEHANDLER_OVERRIDE),
		 readl(pipe + PIPEHANDLER_MUX_CTRL),
		 readl(pipe + PIPEHANDLER_AON_GEN),
		 readl(pipe + PIPEHANDLER_NONSELECTED),
		 readl(pipe + PIPEHANDLER_USB2_CONFIG));
	diag_set_port(dev, what, val);
}

/* A table of <offset mask value>, all inside the block, or nothing is written. */
static int diag_tunable(struct udevice *dev, void __iomem *base, u32 size,
			const char *name)
{
	const fdt32_t *p;
	int len, i;

	p = dev_read_prop(dev, name, &len);
	if (!p)
		return 0;
	if (!base || len <= 0 || len % (3 * sizeof(*p)))
		return -EINVAL;
	for (i = 0; i < len / 4; i += 3) {
		u32 off = fdt32_to_cpu(p[i]);

		if (off % sizeof(u32) || off > size - sizeof(u32))
			return -EINVAL;
	}
	for (i = 0; i < len / 4; i += 3)
		clrsetbits_le32(base + fdt32_to_cpu(p[i]), fdt32_to_cpu(p[i + 1]),
				fdt32_to_cpu(p[i + 2]));

	return len / (3 * sizeof(*p));
}

/* The PIPE handler's setting, which Linux keeps for the dummy PIPE clock too */
static void diag_tune_pipe(struct udevice *dev)
{
	struct ofnode_phandle_args args;
	struct udevice *rst;
	fdt_size_t size;
	void __iomem *pipe;
	char val[16];

	if (dev_read_phandle_with_args(dev, "resets", "#reset-cells", 0, 0, &args) ||
	    uclass_find_device_by_ofnode(UCLASS_RESET, args.node, &rst))
		return;
	pipe = dev_read_addr_size_name_ptr(rst, "pipehandler", &size);
	snprintf(val, sizeof(val), "%d",
		 diag_tunable(rst, pipe, pipe ? size : 0, "apple,tunable-pipehandler"));
	diag_set_port(dev, "tunepipe", val);
}

void apple_usb_diag_step(struct udevice *dev, const char *step, int ret)
{
	char val[64];

	if (!diag_is_ours(dev))
		return;
	/* Before anything is written to the PHY: how it was handed over */
	if (pass == 1 && !strcmp(step, "reset_get") && !ret)
		diag_phy(dev, "phyin", false);
	if (pass == 3 && !strcmp(step, "reset_assert") && !ret)
		diag_tune_pipe(dev);
	if (!strcmp(step, "reset_deassert"))
		diag_phy(dev, "phy", true);
	snprintf(val, sizeof(val), "%s ret=%d ms=%lu", step, ret, get_timer(0));
	diag_set_port(dev, "probe", val);
}

void apple_usb_diag_connect(struct udevice *hub, int port, uint status,
			    uint change, int ret)
{
	struct udevice *bus = dev_get_parent(hub);
	char what[12], val[64];

	/* Only a host's own ports, not those of a hub behind it */
	if (!bus || device_get_uclass_id(bus) != UCLASS_USB || !diag_is_ours(bus))
		return;
	snprintf(what, sizeof(what), "conn%d", port);
	snprintf(val, sizeof(val), "status=%x change=%x ret=%d ms=%lu", status,
		 change, ret, get_timer(0));
	diag_set_port(bus, what, val);
}

/* What dwc3_apple_apply_tunables() of Linux sets, in its order. */
void apple_usb_diag_core_ready(struct udevice *dev, void __iomem *hccr)
{
	void __iomem *cfg;
	fdt_size_t size;
	char val[96];
	int def, host, dbg, cfg_host, link;

	if (pass != 3 || !diag_is_ours(dev))
		return;
	cfg = dev_read_addr_size_name_ptr(dev, "drd-cfg", &size);
	def = diag_tunable(dev, hccr + DWC3_REG_OFFSET, 0x600,
			   "apple,tunable-gbl-default");
	host = diag_tunable(dev, hccr + DWC3_REG_OFFSET, 0x600,
			    "apple,tunable-gbl-host");
	dbg = diag_tunable(dev, hccr + 0xd800, 0x800, "apple,tunable-dbg");
	cfg_host = diag_tunable(dev, cfg, cfg ? size : 0, "apple,tunable-cfg-host");
	link = diag_tunable(dev, hccr + 0xd000, 0x800, "apple,tunable-link");
	snprintf(val, sizeof(val), "gbl-default=%d gbl-host=%d dbg=%d cfg-host=%d link=%d",
		 def, host, dbg, cfg_host, link);
	diag_set_port(dev, "tune", val);
}

static void diag_dart(struct udevice *dev)
{
	struct ofnode_phandle_args args;
	void __iomem *base;
	struct udevice *dart;
	char what[8], val[96];
	int i;

	for (i = 0; i < 2; i++) {
		if (dev_read_phandle_with_args(dev, "iommus", "#iommu-cells", 0,
					       i, &args) ||
		    uclass_find_device_by_ofnode(UCLASS_IOMMU, args.node, &dart) ||
		    !device_active(dart))
			continue;
		base = dev_read_addr_ptr(dart);
		if (!base || args.args_count != 1 || args.args[0] > 15)
			continue;
		snprintf(what, sizeof(what), "dart%d", i);
		snprintf(val, sizeof(val), "tcr=%x err=%x addr=%x%08x",
			 readl(base + DART_TCR + 4 * args.args[0]),
			 readl(base + DART_ERROR), readl(base + DART_ERROR_ADDR_HI),
			 readl(base + DART_ERROR_ADDR_LO));
		diag_set_port(dev, what, val);
	}
}

static void diag_host(struct udevice *dev)
{
	struct xhci_ctrl *ctrl = dev_get_priv(dev);
	struct udevice *hub, *child;
	struct usb_device *udev;
	struct dwc3 *core;
	char val[256];
	int i, ports, len;

	/* A probe that failed has said so; its controller is in reset. */
	if (!device_active(dev))
		return;
	core = (void *)ctrl->hccr + DWC3_REG_OFFSET;
	ports = min_t(int, HCS_MAX_PORTS(xhci_readl(&ctrl->hccr->cr_hcsparams1)), 4);

	len = snprintf(val, sizeof(val), "cmd=%x sts=%x",
		       xhci_readl(&ctrl->hcor->or_usbcmd),
		       xhci_readl(&ctrl->hcor->or_usbsts));
	for (i = 0; i < ports; i++)
		len += snprintf(val + len, sizeof(val) - len, " p%d=%x", i + 1,
				xhci_readl(&ctrl->hcor->portregs[i].or_portsc));
	diag_set_port(dev, "xhci", val);

	snprintf(val, sizeof(val), "id=%x gctl=%x gsts=%x guctl=%x u2=%x u3=%x",
		 readl(&core->g_snpsid), readl(&core->g_ctl), readl(&core->g_sts),
		 readl(&core->g_uctl), readl(&core->g_usb2phycfg[0]),
		 readl(&core->g_usb3pipectl[0]));
	diag_set_port(dev, "core", val);

	diag_dart(dev);
	diag_phy(dev, "phyend", true);

	len = snprintf(val, sizeof(val), "none");
	device_find_first_child(dev, &hub);
	if (hub) {
		len = 0;
		for (device_find_first_child(hub, &child); child && len < 200;
		     device_find_next_child(&child)) {
			udev = dev_get_parent_priv(child);
			if (!device_active(child) || !udev)
				continue;
			len += snprintf(val + len, sizeof(val) - len, "%04x:%04x ",
					le16_to_cpu(udev->descriptor.idVendor),
					le16_to_cpu(udev->descriptor.idProduct));
		}
		if (!len)
			snprintf(val, sizeof(val), "none");
	}
	diag_set_port(dev, "devs", val);
}

static void diag_video(void)
{
	struct udevice *dev;
	struct video_priv *priv;
	struct video_uc_plat *plat;

	uclass_find_first_device(UCLASS_VIDEO, &dev);
	if (!dev) {
		diag_set("video", "dev", "none");
		return;
	}
	priv = dev_get_uclass_priv(dev);
	plat = dev_get_uclass_plat(dev);
	if (!device_active(dev)) {
		diag_set("video", "dev", "%s not probed", dev->name);
		return;
	}
	diag_set("video", "dev", "%s %dx%d base=%lx quiet=%d", dev->name,
		 priv->xsize, priv->ysize, (ulong)plat->base,
		 vidconsole_quiet_boot());
}

static void diag_hpms(void)
{
	struct udevice *dev, *next;
	struct uclass *uc;
	char who[12], val[256];

	if (uclass_get(UCLASS_MISC, &uc))
		return;
	uclass_foreach_dev_safe(dev, next, uc) {
		if (!device_is_compatible(dev, "apple,sn201202x"))
			continue;
		snprintf(who, sizeof(who), "hpm%x", (uint)dev_read_u32_default(dev, "reg", 0));
		if (device_probe(dev)) {
			diag_set(who, "state", "no probe");
			continue;
		}
		apple_sn201202x_diag(dev, val, sizeof(val));
		diag_set(who, "state", "%s", val);
	}
}

/* Returns whether there is USB storage. */
static bool diag_report(void)
{
	struct udevice *dev;
	struct uclass *uc;
	int max;

	if (!uclass_get(UCLASS_USB, &uc)) {
		uclass_foreach_dev(dev, uc) {
			if (diag_is_ours(dev))
				diag_host(dev);
		}
	}
	max = blk_find_max_devnum(UCLASS_USB);
	diag_set("usb", "storage", "%s max=%d ms=%lu", max < 0 ? "no" : "yes", max,
		 get_timer(0));

	return max >= 0;
}

/* next: what runs after this save, so a hang there can be told */
static void diag_save(const char *next)
{
	env_set_ulong("u126_pass", pass);
	env_set("u126_next", next);
	env_save();
}

/* A file from an earlier boot must not be read as this one's. */
static int diag_forget(void)
{
	char *res = NULL, *line, *next, *eq;

	if (!of_machine_is_compatible("apple,t6040") &&
	    !of_machine_is_compatible("apple,t6041"))
		return 0;
	if (hexport_r(&env_htab, '\n', 0, &res, 0, 0,
		      NULL) < 0)
		return 0;
	for (line = res; line && *line; line = next) {
		next = strchr(line, '\n');
		if (next)
			*next++ = '\0';
		eq = strchr(line, '=');
		if (!eq || strncmp(line, "u126_", 5))
			continue;
		*eq = '\0';
		env_set(line, NULL);
	}
	free(res);

	return 0;
}

EVENT_SPY_SIMPLE(EVT_LAST_STAGE_INIT, diag_forget);

static int diag_run(void)
{
	bool found;

	if (!of_machine_is_compatible("apple,t6040") &&
	    !of_machine_is_compatible("apple,t6041"))
		return 0;

	env_set("u126_build", version_string);
	diag_video();
	found = diag_report();
	diag_save(found ? "done" : "hpm");
	while (!found && pass < DIAG_PASSES) {
		pass++;
		if (pass == 2) {
			diag_hpms();
			diag_save("usb reset");
		}
		run_command("usb reset", 0);
		found = diag_report();
		diag_save(found || pass == DIAG_PASSES ? "done" : "usb reset");
	}

	return 0;
}

EVENT_SPY_SIMPLE(EVT_POST_PREBOOT, diag_run);
