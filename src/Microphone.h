// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "Accessory.h"

// The microphone's driver, usbmic.prx: on its own, or with the camera. See docs/usb-protocol.md.
class Microphone {
public:
	void OnCommand(const Command &command, Link &link);
	// Sends a short beep every second while it's on.
	void Tick(Link &link);

private:
	// The sample rate, and how many samples and packets it has sent.
	int rate_ = 0;
	uint64_t sample_ = 0;
	uint64_t packet_ = 0;
};

// The microphone on its own (Skype, Talkman).
class MicAccessory : public Accessory {
public:
	const char *Name() const override { return "microphone"; }
	uint16_t Bit() const override { return ACC_BIT_MIC; }
	void GetInfo(uint8_t info[8]) const override;
	// The driver checks the info when it's attached.
	bool NeedsAttach() const override { return true; }
	void OnCommand(const Command &command, Link &link) override { mic_.OnCommand(command, link); }
	void Tick(uint64_t nowUs, Link &link) override { mic_.Tick(link); }

private:
	Microphone mic_;
};
