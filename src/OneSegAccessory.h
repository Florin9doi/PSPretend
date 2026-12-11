// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <memory>

#include "Accessory.h"
#include "oneseg/OneSeg.h"

// The Japanese 1seg tuner. See docs/usb-protocol.md for its commands.
class OneSegAccessory : public Accessory {
public:
	const char *Name() const override { return "1seg tuner"; }
	uint16_t Bit() const override { return ACC_BIT_TUNER; }
	void OnCommand(const Command &command, Link &link) override;
	void Tick(uint64_t nowUs, Link &link) override;

private:
	uint16_t SetKey(const std::vector<uint8_t> &payload);
	void Stop(Link &link);
	void AddPacket(const uint8_t *ts);
	void ReplyStatus(uint8_t command, uint16_t status, Link &link);

	int channel_ = 0;
	bool streaming_ = false;
	bool haveKey_ = false;
	uint8_t key_[16]{};
	// CBC runs on from one packet to the next.
	uint8_t iv_[16]{};
	uint64_t startUs_ = 0;
	uint64_t lastSentUs_ = 0;
	std::unique_ptr<OneSeg::StreamGenerator> stream_;
	// Encrypted packets.
	std::vector<uint8_t> pending_;
};
