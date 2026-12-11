// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "Accessory.h"

// The camera (Go!Cam, Chotto Shot). See docs/usb-protocol.md for its commands.
class CameraAccessory : public Accessory {
public:
	const char *Name() const override { return "camera"; }
	uint16_t Bit() const override { return ACC_BIT_CAMERA; }
	// The camera has a microphone, and some applications start its driver too.
	uint16_t HandshakeBits() const override { return ACC_BIT_CAMERA | ACC_BIT_MIC; }
	void OnCommand(const Command &command, Link &link) override;
	void Tick(uint64_t nowUs, Link &link) override;

private:
	void StartVideo(const std::vector<uint8_t> &payload, Link &link);
	void TakeStill(const std::vector<uint8_t> &payload, Link &link);
	void OnMicCommand(const Command &command, Link &link);
	void SendSound(Link &link);

	bool video_ = false;
	int width_ = 0;
	int height_ = 0;
	size_t maxSize_ = 0;
	uint64_t frameUs_ = 0;
	uint64_t nextFrameUs_ = 0;
	uint32_t frame_ = 0;
	double zoom_ = 1.0;
	// The microphone's sample rate, and how many samples it has sent.
	int micRate_ = 0;
	uint64_t micSample_ = 0;
	uint64_t micPacket_ = 0;
	// The rest of a video frame, then that of a still.
	std::vector<uint8_t> pending_;
	std::vector<uint8_t> still_;
};
