// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <memory>

#include "Accessory.h"
#include "tdmb/TDmb.h"

// The T-DMB tuner. See docs/usb-protocol.md for its commands.
class DmbAccessory : public Accessory {
public:
	const char *Name() const override { return "T-DMB tuner"; }
	uint16_t Bit() const override { return ACC_BIT_TUNER; }
	void OnCommand(const Command &command, Link &link) override;
	void Tick(uint64_t nowUs, Link &link) override;

private:
	enum class Mode { IDLE, FIC, SERVICE };

	void Start(Mode mode, Link &link);
	void Stop(Link &link);
	void ReplyStatus(uint8_t command, uint16_t status, Link &link);

	Mode mode_ = Mode::IDLE;
	uint32_t frequency_ = 0;
	uint8_t subChId_ = 0;
	uint64_t startUs_ = 0;
	uint64_t sentBytes_ = 0;
	uint32_t frame_ = 0;
	std::unique_ptr<TDmb::StreamGenerator> stream_;
	std::vector<uint8_t> pending_;
};
