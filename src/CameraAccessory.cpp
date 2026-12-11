// SPDX-License-Identifier: GPL-2.0-or-later
#include "CameraAccessory.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "Picture.h"

enum : uint8_t {
	CAMERA_START_VIDEO = 0x01,
	CAMERA_STOP_VIDEO = 0x02,
	CAMERA_TAKE_STILL = 0x03,
	CAMERA_STOP_STILL = 0x04,
	CAMERA_SET_ZOOM = 0x05,
	CAMERA_GET_VERSION = 0x09,
	CAMERA_GET_STATE = 0x2B,
	CAMERA_READ_REGISTER_8 = 0x40,
	CAMERA_READ_REGISTER_16 = 0x43,
	// The answer to these, with the command in wValue.
	CAMERA_REQUEST_REPLY = 0x09,
};

// The microphone's own.
enum : uint8_t {
	MIC_START = 0x01,
	MIC_STOP = 0x02,
	MIC_START_COMPRESSED = 0x03,
};

enum {
	// A video frame goes out in packets of this size, up to a shorter one.
	VIDEO_PACKET = 0x380,
	VIDEO_BLOCK = 64,
	// From version 0x500 on, the driver expects stills and frame sizes sent differently.
	CAMERA_VERSION = 0x0100,
	// In tenths.
	ZOOM_MIN = 10,
	ZOOM_MAX = 28,
};

// What the driver sends for each resolution.
static const struct { int width, height; } resolutions[] = {
	{ 1280, 1024 }, { 1024, 768 }, { 640, 480 }, { 352, 288 }, { 320, 240 },
	{ 176, 144 }, { 160, 120 }, { 480, 272 }, { 360, 272 }, { 1280, 960 },
};

static const int frameTimesUs[] = { 266667, 200000, 133333, 100000, 66667, 50000, 33333, 16667 };

static uint32_t ReadLE32(const uint8_t *p) {
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void WriteLE32(uint8_t *p, uint32_t value) {
	for (int i = 0; i < 4; i++) {
		p[i] = (uint8_t)(value >> (8 * i));
	}
}

void CameraAccessory::OnCommand(const Command &command, Link &link) {
	if (!(command.bits & ACC_BIT_CAMERA)) {
		OnMicCommand(command, link);
		return;
	}
	switch (command.id) {
	case CAMERA_START_VIDEO:
		StartVideo(command.payload, link);
		break;

	case CAMERA_STOP_VIDEO:
	case CAMERA_STOP_STILL:
		printf("Camera stopped\n");
		video_ = false;
		pending_.clear();
		still_.clear();
		link.ResetInterface();
		break;

	case CAMERA_TAKE_STILL:
		TakeStill(command.payload, link);
		break;

	case CAMERA_SET_ZOOM:
		if (!command.payload.empty()) {
			zoom_ = std::clamp<int>(command.payload[0], ZOOM_MIN, ZOOM_MAX) / 10.0;
			printf("Zoom: %.1fx\n", zoom_);
		}
		break;

	case CAMERA_GET_VERSION:
	{
		const uint8_t version[2] = { CAMERA_VERSION & 0xFF, CAMERA_VERSION >> 8 };
		link.Request(CAMERA_REQUEST_REPLY, command.id, version, sizeof(version));
		break;
	}

	case CAMERA_GET_STATE:
	{
		// Byte 2 is the lens: 1 if it points away from the player.
		const uint8_t state[4] = { 0, 0, 1, 0 };
		link.Request(CAMERA_REQUEST_REPLY, command.id, state, sizeof(state));
		break;
	}

	case CAMERA_READ_REGISTER_8:
	case CAMERA_READ_REGISTER_16:
	{
		const uint8_t value[4]{};
		link.Request(CAMERA_REQUEST_REPLY, command.id, value, sizeof(value));
		break;
	}

	default:
		// Picture settings, like the brightness. They have no answer.
		break;
	}
}

void CameraAccessory::OnMicCommand(const Command &command, Link &link) {
	switch (command.id) {
	case MIC_START:
	{
		const int kilohertz = command.payload.size() >= 14 ? command.payload[12] | (command.payload[13] << 8) : 0;
		switch (kilohertz) {
		case 11: micRate_ = 11025; break;
		case 22: micRate_ = 22050; break;
		case 44: micRate_ = 44100; break;
		case 48: micRate_ = 48000; break;
		default:
			fprintf(stderr, "Bad microphone settings\n");
			return;
		}
		micSample_ = micPacket_ = 0;
		if (link.StartMic()) {
			printf("Microphone: %d Hz\n", micRate_);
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
void CameraAccessory::SendSound(Link &link) {
	while (const int packets = link.MicRoom()) {
		std::vector<uint8_t> data;
		std::vector<int> lengths;
		for (int i = 0; i < packets; i++) {
			micPacket_++;
			const uint64_t end = micPacket_ * micRate_ / 1000;
			lengths.push_back((int)(end - micSample_) * 2);
			for (; micSample_ < end; micSample_++) {
				const double t = (double)(micSample_ % micRate_) / micRate_;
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

void CameraAccessory::StartVideo(const std::vector<uint8_t> &payload, Link &link) {
	if (payload.size() < 0x1E || payload[1] >= sizeof(resolutions) / sizeof(resolutions[0]) || payload[2] >= sizeof(frameTimesUs) / sizeof(frameTimesUs[0])) {
		fprintf(stderr, "Bad video settings\n");
		return;
	}
	width_ = resolutions[payload[1]].width;
	height_ = resolutions[payload[1]].height;
	frameUs_ = frameTimesUs[payload[2]];
	maxSize_ = ReadLE32(&payload[0x1A]);
	nextFrameUs_ = NowUs();
	pending_.clear();
	printf("Video: %dx%d, %.2f frames per second, up to %zu bytes each\n", width_, height_, 1e6 / frameUs_, maxSize_);

	IsoFormat format;
	format.packetSize = VIDEO_PACKET;
	format.shortPackets = true;
	format.packetsPerTransfer = 1;
	// The driver has two buffers of a packet each. If packets can be closer together than 1 ms, only
	// have two on their way, so that it keeps up.
	format.transfers = link.IsoIntervalUs() >= 1000 ? 16 : 2;
	video_ = link.StartIsoOut(format);
}

void CameraAccessory::TakeStill(const std::vector<uint8_t> &payload, Link &link) {
	if (payload.size() < 0x14 || payload[7] >= sizeof(resolutions) / sizeof(resolutions[0])) {
		fprintf(stderr, "Bad still settings\n");
		return;
	}
	video_ = false;
	pending_.clear();
	link.ResetInterface();

	const auto &resolution = resolutions[payload[7]];
	const size_t maxSize = ReadLE32(payload.data());
	std::vector<uint8_t> jpeg = EncodePicture(resolution.width, resolution.height, frame_++, zoom_, maxSize);
	printf("Still: %dx%d, %zu bytes of %zu\n", resolution.width, resolution.height, jpeg.size(), maxSize);
	if (jpeg.empty()) {
		fprintf(stderr, "The picture doesn't fit\n");
		return;
	}
	// Exactly this long a packet, with the size of what follows.
	uint8_t header[6]{};
	WriteLE32(header, (uint32_t)jpeg.size());
	if (link.SendBulk(header, sizeof(header)) == sizeof(header)) {
		still_ = std::move(jpeg);
	}
}

// Adds a comment to the JPEG with its size, which is how the driver tells when it has the frame.
static std::vector<uint8_t> MakeVideoFrame(const std::vector<uint8_t> &jpeg) {
	std::vector<uint8_t> frame = { 0xFF, 0xD8, 0xFF, 0xFE, 0x00, 0x0A, 0, 0, 0, 0, 0, 0, 0, 0 };
	// The PSP loses the end of a frame whose size isn't a multiple of 4, so fill up whole 64 byte
	// blocks with a second comment, which takes at least 4 bytes. The last packet has to be a short one.
	const size_t size = frame.size() + jpeg.size() - 2;
	size_t padding = (VIDEO_BLOCK - size % VIDEO_BLOCK) % VIDEO_BLOCK;
	if (padding > 0 && padding < 4) {
		padding += VIDEO_BLOCK;
	}
	if ((size + padding) % VIDEO_PACKET == 0) {
		padding += VIDEO_BLOCK;
	}
	if (padding > 0) {
		const size_t length = padding - 2;
		frame.insert(frame.end(), { 0xFF, 0xFE, (uint8_t)(length >> 8), (uint8_t)length });
		frame.insert(frame.end(), padding - 4, 0);
	}
	frame.insert(frame.end(), jpeg.begin() + 2, jpeg.end());
	WriteLE32(&frame[6], (uint32_t)frame.size());
	return frame;
}

void CameraAccessory::Tick(uint64_t nowUs, Link &link) {
	SendSound(link);
	if (video_) {
		if (pending_.empty() && nowUs >= nextFrameUs_) {
			nextFrameUs_ = std::max(nextFrameUs_ + frameUs_, nowUs);
			// Room for the comments.
			const size_t extra = 12 + 2 * VIDEO_BLOCK + 3;
			const std::vector<uint8_t> jpeg = EncodePicture(width_, height_, frame_++, zoom_, maxSize_ > extra ? maxSize_ - extra : 0);
			if (!jpeg.empty()) {
				pending_ = MakeVideoFrame(jpeg);
			}
		}
		const size_t sent = link.SendIso(pending_.data(), pending_.size());
		pending_.erase(pending_.begin(), pending_.begin() + sent);
	}
	if (!still_.empty()) {
		// Some at a time, so that commands still get through.
		const size_t sent = link.SendBulk(still_.data(), std::min<size_t>(still_.size(), 64 * 32));
		still_.erase(still_.begin(), still_.begin() + sent);
	}
}
