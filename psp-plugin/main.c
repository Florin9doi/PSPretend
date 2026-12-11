// SPDX-License-Identifier: GPL-2.0-or-later
// Makes the PSP accept a PC as a USB accessory, see ../docs/usb-protocol.md:
// - Keeps usb.prx's "accessory power is on" flag set when a USB host reads the PSP's descriptors, so
//   that a PC can do the accessory handshake afterwards.
// - Makes sceUsbAccGetAuthStat return success as soon as the PSP is configured. A PC configures it
//   before the handshake, and 1Seg drops the connection if it isn't authenticated by then.
#include <pspkernel.h>
#include <systemctrl.h>
#include <string.h>

PSP_MODULE_INFO("PCUsbAccessory", 0x1000, 1, 0);

typedef struct {
	const char *module;
	u32 offset;
	u32 mask;
	u32 opcode;
} NopPatch;

// For 6.60.
static const NopPatch patches[] = {
	// "sw zero, <flag>(s0)", in the function that turns the power off. The bottom half is the
	// relocated address.
	{ "sceUSB_Driver", 0x8B48, 0xFFFF0000, 0xAE000000 },
	// "movz s0, a0, v0", which picks the error in sceUsbAccGetAuthStat.
	{ "sceUSB_Acc_Driver", 0x64, 0xFFFFFFFF, 0x0082800A },
};

#define PATCH_COUNT (sizeof(patches) / sizeof(patches[0]))

static STMOD_HANDLER previous;

static void Apply(const NopPatch *patch, u32 text) {
	volatile u32 *opcode = (volatile u32 *)(text + patch->offset);
	// Don't touch a module that isn't the one we know.
	if ((*opcode & patch->mask) != patch->opcode) {
		return;
	}
	*opcode = 0;
	sceKernelDcacheWritebackInvalidateRange((const void *)opcode, 4);
	sceKernelIcacheInvalidateAll();
}

static int OnModuleStart(SceModule *module) {
	u32 i;
	for (i = 0; i < PATCH_COUNT; i++) {
		if (strcmp(module->modname, patches[i].module) == 0) {
			Apply(&patches[i], module->text_addr);
		}
	}
	return previous ? previous(module) : 0;
}

int module_start(SceSize args, void *argp) {
	u32 i;
	for (i = 0; i < PATCH_COUNT; i++) {
		SceModule *module = sceKernelFindModuleByName(patches[i].module);
		if (module) {
			Apply(&patches[i], module->text_addr);
		}
	}
	previous = sctrlHENSetStartModuleHandler(OnModuleStart);
	return 0;
}

int module_stop(SceSize args, void *argp) {
	return 0;
}
