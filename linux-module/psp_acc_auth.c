// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Sends the PSP's accessory handshake before Linux reads the device's first descriptor.
 *
 * A PSP turns accessories away once the host has read a descriptor (see docs/usb-protocol.md), and
 * the kernel does that before any program can open the device. This puts a probe on
 * usb_control_msg(), which is what reads the first descriptor. No other device is known by its IDs
 * that early, so name the port the PSP is plugged into:
 *
 *   insmod psp_acc_auth.ko port=1-2
 */
#ifndef CONFIG_X86_64
#error "The probe reads x86-64 argument registers"
#endif

#include <linux/kprobes.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/usb.h>

static char *port = "";
module_param(port, charp, 0644);
MODULE_PARM_DESC(port, "Port the PSP is plugged into, as in /sys/bus/usb/devices (like 1-2)");

/* In this module, so calls from here aren't redirected again. */
static noinline int hooked_control_msg(struct usb_device *dev, unsigned int pipe, __u8 request,
	__u8 requesttype, __u16 value, __u16 index, void *data, __u16 size, int timeout)
{
	u8 *answer = kmalloc(1, GFP_NOIO);
	int i, ret;

	if (answer) {
		/* Usually the accessory interface is one of the first two. */
		for (i = 0; i < 2; i++) {
			*answer = 0xFF;
			/* All accessory bits, since what the PSP wants isn't known yet. */
			ret = usb_control_msg(dev, usb_rcvctrlpipe(dev, 0), 1,
				USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_INTERFACE, 0xFFFF, i, answer, 1, 500);
			dev_info(&dev->dev, "PSP accessory handshake, interface %d: %d, answer %02x\n", i, ret, *answer);
			if (ret == 1 && *answer == 0)
				break;
		}
		kfree(answer);
	}
	/* The barrier keeps this from being a tail call, which would return to our caller and look like
	 * a call from there. */
	ret = usb_control_msg(dev, pipe, request, requesttype, value, index, data, size, timeout);
	barrier();
	return ret;
}

static int pre_handler(struct kprobe *p, struct pt_regs *regs)
{
	struct usb_device *dev = (struct usb_device *)regs->di;
	u8 request = (u8)regs->dx;
	u8 requesttype = (u8)regs->cx;
	u16 value = (u16)regs->r8;
	unsigned long caller = *(unsigned long *)regs->sp;

	if (within_module(caller, THIS_MODULE))
		return 0;
	/* Only while it's being enumerated. */
	if (requesttype != USB_DIR_IN || request != USB_REQ_GET_DESCRIPTOR ||
	    value != (USB_DT_DEVICE << 8) || dev->state >= USB_STATE_CONFIGURED)
		return 0;
	if (!*port || strcmp(dev_name(&dev->dev), port))
		return 0;

	regs->ip = (unsigned long)hooked_control_msg;
	return 1;
}

static struct kprobe probe = {
	.symbol_name = "usb_control_msg",
	.pre_handler = pre_handler,
};

static int __init psp_acc_auth_init(void)
{
	if (!*port) {
		pr_err("psp_acc_auth: give the PSP's port, like port=1-2\n");
		return -EINVAL;
	}
	return register_kprobe(&probe);
}

static void __exit psp_acc_auth_exit(void)
{
	unregister_kprobe(&probe);
}

module_init(psp_acc_auth_init);
module_exit(psp_acc_auth_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Sends the PSP accessory handshake before enumeration");
