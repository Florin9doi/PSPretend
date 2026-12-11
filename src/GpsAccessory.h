// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "Accessory.h"

// The GPS receiver: a SiRF chip behind a USB serial port. See docs/usb-protocol.md.
class GpsAccessory : public Accessory {
public:
	const char *Name() const override { return "GPS receiver"; }
	uint16_t Bit() const override { return ACC_BIT_GPS; }
	void GetInfo(uint8_t info[8]) const override;
	bool NeedsAttach() const override { return true; }
	void OnCommand(const Command &command, Link &link) override;
	void Tick(uint64_t nowUs, Link &link) override;

private:
	void Receive(const uint8_t *data, size_t size);
	void OnMessage(const uint8_t *data, size_t size);
	void AddMessage(const std::vector<uint8_t> &message);
	void AddNavigation();

	bool running_ = false;
	uint64_t nextFixUs_ = 0;
	std::vector<uint8_t> received_;
	std::vector<uint8_t> pending_;
};
