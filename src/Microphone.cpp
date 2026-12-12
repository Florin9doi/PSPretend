// SPDX-License-Identifier: GPL-2.0-or-later
#include "Microphone.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

enum : uint8_t {
	MIC_START = 0x01,
	MIC_STOP = 0x02,
	MIC_START_COMPRESSED = 0x03,
};

void Microphone::OnCommand(const Command &command, Link &link) {
	switch (command.id) {
	case MIC_START:
	{
		const int kilohertz = command.payload.size() >= 14 ? command.payload[12] | (command.payload[13] << 8) : 0;
		switch (kilohertz) {
		case 11: rate_ = 11025; break;
		case 22: rate_ = 22050; break;
		case 44: rate_ = 44100; break;
		case 48: rate_ = 48000; break;
		default:
			fprintf(stderr, "Bad microphone settings\n");
			return;
		}
		sample_ = packet_ = 0;
		if (link.StartMic()) {
			printf("Microphone: %d Hz\n", rate_);
		}
		break;
	}

	case MIC_STOP:
		printf("Microphone stopped\n");
		link.StopMic();
		break;

	case MIC_START_COMPRESSED:
		fprintf(stderr, "The PSP wants compressed sound from the microphone, which isn't simulated yet\n");
		break;

	default:
		printf("Unknown microphone command %02x (%zu bytes)\n", command.id, command.payload.size());
		break;
	}
}

// A short beep every second, in 16-bit mono.
void Microphone::Tick(Link &link) {
	while (const int packets = link.MicRoom()) {
		std::vector<uint8_t> data;
		std::vector<int> lengths;
		for (int i = 0; i < packets; i++) {
			packet_++;
			const uint64_t end = packet_ * rate_ / 1000;
			lengths.push_back((int)(end - sample_) * 2);
			for (; sample_ < end; sample_++) {
				const double t = (double)(sample_ % rate_) / rate_;
				const double length = 0.1;
				const double fade = std::min(std::min(t, length - t) / 0.01, 1.0);
				const int value = t < length ? (int)(8000 * fade * sin(2 * 3.14159265358979 * 1000 * t)) : 0;
				data.push_back((uint8_t)value);
				data.push_back((uint8_t)(value >> 8));
			}
		}
		if (!link.SendMic(data, lengths)) {
			break;
		}
	}
}

// usbmic.prx compares it with these when it's attached: a vendor ID, a product ID and two versions.
void MicAccessory::GetInfo(uint8_t info[8]) const {
	static const uint8_t bytes[8] = { 0x4C, 0x05, 0x5B, 0x02, 0x01, 0x10, 0x01, 0x00 };
	memcpy(info, bytes, sizeof(bytes));
}
