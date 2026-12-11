// SPDX-License-Identifier: GPL-2.0-or-later
#include "OneSegAccessory.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#include "aes/rijndael.h"

enum : uint8_t {
	ONESEG_START = 0x01,
	ONESEG_STOP = 0x02,
	ONESEG_TUNE = 0x03,
	ONESEG_SCAN = 0x04,
	ONESEG_INIT_TUNER = 0x05,
	ONESEG_GET_MODULE = 0x08,
	ONESEG_SET_KEY = 0x09,
	ONESEG_GET_VERSION = 0x0A,
	ONESEG_GET_DEBUG = 0xFF,
};

enum : uint16_t {
	ONESEG_STATUS_OK = 0,
	ONESEG_STATUS_ERROR = 0x0081,
};

enum {
	TS_PACKET = 188,
	// A TS packet and 4 bytes of zeros.
	USB_PACKET = 192,
	KEYS = 64,
	// Where 6.61's oneseg_core.prx has the key table, if it's loaded at 0.
	KEY_TABLE_ADDRESS = 0x6C648,
};

// With nothing to send, a null packet goes out this often.
static const uint64_t FILL_US = 4000;

std::vector<uint8_t> g_oneSegKeys;

static uint32_t ReadLE32(const uint8_t *p) {
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Takes the bare table, or a decrypted oneseg_core.prx.
bool LoadOneSegKeys(const char *path) {
	FILE *file = fopen(path, "rb");
	if (!file) {
		fprintf(stderr, "Can't open %s\n", path);
		return false;
	}
	std::vector<uint8_t> data;
	uint8_t block[4096];
	size_t size;
	while (data.size() < 4 * 1024 * 1024 && (size = fread(block, 1, sizeof(block), file)) > 0) {
		data.insert(data.end(), block, block + size);
	}
	fclose(file);

	size_t start = 0;
	if (data.size() > 64 && !memcmp(data.data(), "\x7F" "ELF", 4)) {
		// Find the segment that has the table.
		const uint32_t headers = ReadLE32(&data[28]);
		const int headerCount = data[44] | (data[45] << 8);
		bool found = false;
		for (int i = 0; i < headerCount && !found; i++) {
			const uint64_t header = headers + (uint64_t)i * 32;
			if (header + 32 > data.size()) {
				break;
			}
			const uint64_t offset = ReadLE32(&data[header + 4]);
			const uint32_t address = ReadLE32(&data[header + 8]);
			const uint64_t fileSize = ReadLE32(&data[header + 16]);
			found = address <= KEY_TABLE_ADDRESS && KEY_TABLE_ADDRESS + KEYS * 16 <= address + fileSize && offset + fileSize <= data.size();
			start = (size_t)(offset + KEY_TABLE_ADDRESS - address);
		}
		if (!found) {
			fprintf(stderr, "%s isn't 6.61's oneseg_core.prx\n", path);
			return false;
		}
	} else if (data.size() != KEYS * 16) {
		fprintf(stderr, "%s is neither a key table (%d bytes) nor a decrypted oneseg_core.prx\n", path, KEYS * 16);
		return false;
	}
	// The first key is all zeros.
	for (int i = 0; i < 16; i++) {
		if (data[start + i]) {
			fprintf(stderr, "There's no key table in %s\n", path);
			return false;
		}
	}
	g_oneSegKeys.assign(data.begin() + start, data.begin() + start + KEYS * 16);
	return true;
}

void OneSegAccessory::ReplyStatus(uint8_t command, uint16_t status, Link &link) {
	const uint8_t data[2] = { (uint8_t)status, (uint8_t)(status >> 8) };
	link.Reply(command, data, sizeof(data));
}

// A key's number in the table, and the session key encrypted with it.
uint16_t OneSegAccessory::SetKey(const std::vector<uint8_t> &payload) {
	if (payload.size() < 17 || payload[0] >= KEYS) {
		return ONESEG_STATUS_ERROR;
	}
	haveKey_ = !g_oneSegKeys.empty();
	if (!haveKey_) {
		fprintf(stderr, "There's no picture without the tuner's keys, see --1seg-keys in README.md\n");
		// The application can still tune and show the signal.
		return ONESEG_STATUS_OK;
	}
	rijndael_ctx ctx;
	rijndael_set_key(&ctx, &g_oneSegKeys[payload[0] * 16], 128);
	rijndael_decrypt(&ctx, &payload[1], key_);
	memcpy(iv_, key_, sizeof(iv_));
	pending_.clear();
	return ONESEG_STATUS_OK;
}

void OneSegAccessory::OnCommand(const Command &command, Link &link) {
	switch (command.id) {
	case ONESEG_START:
	{
		Stop(link);
		IsoFormat format;
		format.packetSize = USB_PACKET;
		streaming_ = link.StartIsoOut(format);
		startUs_ = lastSentUs_ = NowUs();
		break;
	}

	case ONESEG_STOP:
		Stop(link);
		break;

	case ONESEG_TUNE:
		if (command.payload.empty()) {
			ReplyStatus(command.id, ONESEG_STATUS_ERROR, link);
			break;
		}
		channel_ = command.payload[0];
		printf("Tune to channel %d%s\n", channel_, OneSeg::FindChannel(channel_) ? "" : ": no signal");
		ReplyStatus(command.id, ONESEG_STATUS_OK, link);
		break;

	case ONESEG_SCAN:
	{
		const uint64_t channels = OneSeg::ChannelsOnAir();
		uint8_t data[10]{};
		// The low word first, each of them big-endian.
		for (int i = 0; i < 4; i++) {
			data[2 + i] = (uint8_t)(channels >> (24 - 8 * i));
			data[6 + i] = (uint8_t)(channels >> (56 - 8 * i));
		}
		link.Reply(command.id, data, sizeof(data));
		break;
	}

	case ONESEG_GET_MODULE:
	{
		const uint8_t module = 3;
		link.Reply(command.id, &module, 1);
		break;
	}

	case ONESEG_SET_KEY:
		ReplyStatus(command.id, SetKey(command.payload), link);
		break;

	case ONESEG_GET_VERSION:
	{
		const uint8_t version[2] = { 1, 0 };
		link.Reply(command.id, version, sizeof(version));
		break;
	}

	case ONESEG_GET_DEBUG:
	{
		uint8_t status[18]{};
		if (OneSeg::FindChannel(channel_)) {
			// Locked. Then the raw C/N, about 25.6 dB, with no bit errors.
			status[3] = 9;
			status[13] = 0x03;
			status[14] = 0xE0;
		}
		link.Reply(command.id, status, sizeof(status));
		break;
	}

	case ONESEG_INIT_TUNER:
	default:
		// The rest only want a status.
		ReplyStatus(command.id, ONESEG_STATUS_OK, link);
		break;
	}
}

void OneSegAccessory::Stop(Link &link) {
	streaming_ = false;
	stream_.reset();
	pending_.clear();
	link.StopIsoOut();
}

void OneSegAccessory::AddPacket(const uint8_t *ts) {
	uint8_t packet[USB_PACKET]{};
	memcpy(packet, ts, TS_PACKET);
	rijndael_ctx ctx;
	rijndael_set_key(&ctx, key_, 128);
	for (int i = 0; i < USB_PACKET; i += 16) {
		for (int j = 0; j < 16; j++) {
			packet[i + j] ^= iv_[j];
		}
		rijndael_encrypt(&ctx, packet + i, packet + i);
		memcpy(iv_, packet + i, 16);
	}
	pending_.insert(pending_.end(), packet, packet + USB_PACKET);
}

void OneSegAccessory::Tick(uint64_t nowUs, Link &link) {
	const OneSeg::ChannelInfo *info = OneSeg::FindChannel(channel_);
	if (!streaming_ || !haveKey_ || !info || nowUs < startUs_) {
		return;
	}
	if (!stream_) {
		stream_ = std::make_unique<OneSeg::StreamGenerator>(*info, (int64_t)time(nullptr), (int64_t)(startUs_ * 9 / 100));
	}
	// Encrypted packets can't be dropped, the ones after them wouldn't decrypt. So when the link is
	// that far behind, the frames themselves are.
	const bool full = pending_.size() > 256 * 1024;
	while ((uint64_t)stream_->Frame() * 1000000 / TDmb::VIDEO_FPS <= nowUs - startUs_) {
		std::vector<uint8_t> packets;
		stream_->NextFrame(&packets);
		for (size_t i = 0; !full && i + TS_PACKET <= packets.size(); i += TS_PACKET) {
			AddPacket(&packets[i]);
		}
	}
	if (pending_.empty() && nowUs - lastSentUs_ >= FILL_US) {
		uint8_t packet[TS_PACKET];
		memset(packet, 0xFF, sizeof(packet));
		packet[0] = 0x47;
		packet[1] = 0x1F;
		packet[2] = 0xFF;
		packet[3] = 0x10;
		AddPacket(packet);
	}
	const size_t sent = link.SendIso(pending_.data(), pending_.size());
	if (sent) {
		lastSentUs_ = nowUs;
		pending_.erase(pending_.begin(), pending_.begin() + sent);
	}
}
