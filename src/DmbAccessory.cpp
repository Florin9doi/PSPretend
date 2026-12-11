// SPDX-License-Identifier: GPL-2.0-or-later
#include "DmbAccessory.h"

#include <cstdio>
#include <cstring>

enum : uint8_t {
	DMB_START_SERVICE = 0x01,
	DMB_STOP_SERVICE = 0x02,
	DMB_TUNE_SERVICE = 0x03,
	DMB_TUNE_FIC = 0x04,
	DMB_UNKNOWN_08 = 0x08,
	DMB_GET_VERSION = 0x09,
	DMB_START_FIC = 0x0A,
	DMB_STOP_FIC = 0x0B,
	DMB_FIRMWARE_UPDATE = 0xF8,
	DMB_GET_SIGNAL = 0xFD,
};

// The PIDs the generator uses.
enum {
	VIDEO_PID = 0x0113,
	AUDIO_PID = 0x0114,
};

enum : uint16_t {
	DMB_STATUS_OK = 0,
	DMB_STATUS_ERROR = 0x0081,
	DMB_VERSION = 0x0105,
};

// A broadcast has a FIC frame every 96 ms. The application takes 21 packets per frequency, so sending
// them faster makes the scan faster.
static const uint64_t FIC_FRAME_US = 10000;
// Null packets fill a TV channel up to this, about a real T-DMB channel's rate (bytes per second).
static const uint64_t TV_MIN_RATE = 96000;

static uint32_t ReadBE32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

void DmbAccessory::ReplyStatus(uint8_t command, uint16_t status, Link &link) {
	const uint8_t data[2] = { (uint8_t)status, (uint8_t)(status >> 8) };
	link.Reply(command, data, sizeof(data));
}

void DmbAccessory::OnCommand(const Command &command, Link &link) {
	const std::vector<uint8_t> &payload = command.payload;
	switch (command.id) {
	case DMB_START_SERVICE:
		Start(Mode::SERVICE, link);
		break;

	case DMB_START_FIC:
		Start(Mode::FIC, link);
		break;

	case DMB_STOP_SERVICE:
	case DMB_STOP_FIC:
		Stop(link);
		break;

	case DMB_TUNE_SERVICE:
	case DMB_TUNE_FIC:
	{
		const size_t size = command.id == DMB_TUNE_SERVICE ? 6 : 4;
		if (payload.size() < size) {
			ReplyStatus(command.id, DMB_STATUS_ERROR, link);
			break;
		}
		frequency_ = ReadBE32(payload.data());
		subChId_ = command.id == DMB_TUNE_SERVICE ? payload[4] : 0;
		const TDmb::Ensemble *ensemble = TDmb::FindEnsemble(frequency_);
		const TDmb::Service *service = command.id == DMB_TUNE_SERVICE ? TDmb::FindService(frequency_, subChId_) : nullptr;
		printf("Tune to %u kHz: %s%s%s\n", frequency_, ensemble ? ensemble->label : "no signal",
			service ? ", " : "", service ? service->label : "");
		// A frequency without an ensemble isn't an error, there's just no data.
		ReplyStatus(command.id, DMB_STATUS_OK, link);
		break;
	}

	case DMB_UNKNOWN_08:
	{
		const uint8_t zero = 0;
		link.Reply(command.id, &zero, 1);
		break;
	}

	case DMB_GET_VERSION:
		ReplyStatus(command.id, DMB_VERSION, link);
		break;

	case DMB_GET_SIGNAL:
	{
		const bool signal = TDmb::FindEnsemble(frequency_) != nullptr;
		uint8_t info[26]{};
		// 7-9: bits counted for the bit error rate, 11-13: bit errors.
		info[8] = 0x27;
		info[9] = 0x10;
		info[11] = signal ? 0 : 1;
		// 18-21: a noise figure, smaller is better.
		const uint32_t noise = signal ? 50 : 100000;
		info[19] = (uint8_t)(noise >> 16);
		info[20] = (uint8_t)(noise >> 8);
		info[21] = (uint8_t)noise;
		// 23-25: the AGC gains.
		info[23] = 0x24;
		info[24] = 0x50;
		info[25] = signal ? 0x5A : 0xC0;
		link.Reply(command.id, info, sizeof(info));
		break;
	}

	case DMB_FIRMWARE_UPDATE:
		// There's nothing to update.
		ReplyStatus(command.id, DMB_STATUS_ERROR, link);
		break;

	default:
		// Not used by the DMB application. The driver waits for an answer, so give it one.
		printf("Unknown DMB command %02x (%zu bytes)\n", command.id, payload.size());
		ReplyStatus(command.id, DMB_STATUS_OK, link);
		break;
	}
}

void DmbAccessory::Start(Mode mode, Link &link) {
	Stop(link);
	if (!link.StartIsoOut()) {
		return;
	}
	mode_ = mode;
	startUs_ = NowUs();
	sentBytes_ = 0;
	frame_ = 0;
	printf("%s stream started\n", mode == Mode::FIC ? "FIC" : "Channel");
}

void DmbAccessory::Stop(Link &link) {
	if (mode_ != Mode::IDLE) {
		printf("Stream stopped after %llu bytes\n", (unsigned long long)sentBytes_);
	}
	mode_ = Mode::IDLE;
	stream_.reset();
	pending_.clear();
	link.StopIsoOut();
}

// Appends TS packets, without those that --test leaves out.
static void AppendPackets(const std::vector<uint8_t> &packets, std::vector<uint8_t> *out) {
	for (size_t i = 0; i + 188 <= packets.size(); i += 188) {
		const int pid = ((packets[i + 1] & 0x1F) << 8) | packets[i + 2];
		const bool skip = g_tvTest == TvTest::NULL_PACKETS ||
			(g_tvTest == TvTest::NO_VIDEO && pid == VIDEO_PID) ||
			(g_tvTest == TvTest::NO_AUDIO && pid == AUDIO_PID);
		if (!skip) {
			out->insert(out->end(), packets.begin() + i, packets.begin() + i + 188);
		}
	}
}

void DmbAccessory::Tick(uint64_t nowUs, Link &link) {
	const TDmb::Ensemble *ensemble = TDmb::FindEnsemble(frequency_);
	if (mode_ == Mode::IDLE || nowUs < startUs_ || (mode_ == Mode::SERVICE && !ensemble)) {
		return;
	}
	const size_t packetSize = link.IsoPacketSize();
	const uint64_t elapsedUs = nowUs - startUs_ + (mode_ == Mode::SERVICE ? g_leadMs * 1000ULL : 0);

	// What's due by now. The generators can be ahead of the USB link for a while, not forever.
	const bool full = pending_.size() > 256 * 1024;
	if (mode_ == Mode::FIC) {
		while (frame_ * FIC_FRAME_US <= elapsedUs) {
			std::vector<uint8_t> fic;
			// Without an ensemble it's all zeros, so that the scan goes on to the next frequency.
			if (ensemble) {
				TDmb::BuildFicFrame(*ensemble, 0, frame_, &fic);
			}
			frame_++;
			// One frame per packet, at its start.
			fic.resize(packetSize);
			if (!full) {
				pending_.insert(pending_.end(), fic.begin(), fic.end());
			}
		}
	} else if (const TDmb::Service *service = TDmb::FindService(frequency_, subChId_)) {
		if (full) {
			// Keep the stream's clock, so that it resumes where it was.
		} else if (service->IsRadio()) {
			while ((uint64_t)frame_ * TDmb::RADIO_FRAME_US <= elapsedUs) {
				TDmb::BuildRadioFrame(*service, frame_++, &pending_);
			}
		} else {
			if (!stream_) {
				stream_ = std::make_unique<TDmb::StreamGenerator>(*service, 0);
				stream_->SetPlain(g_tvTest == TvTest::PLAIN);
			}
			while ((uint64_t)stream_->Frame() * 1000000 / TDmb::VIDEO_FPS <= elapsedUs) {
				std::vector<uint8_t> packets;
				stream_->NextFrame(&packets);
				AppendPackets(packets, &pending_);
			}
			while (g_tvTest != TvTest::NO_FILL && sentBytes_ + pending_.size() < elapsedUs * TV_MIN_RATE / 1000000) {
				uint8_t packet[188];
				memset(packet, 0xFF, sizeof(packet));
				packet[0] = 0x47;
				packet[1] = 0x1F;
				packet[2] = 0xFF;
				packet[3] = 0x10;
				pending_.insert(pending_.end(), packet, packet + sizeof(packet));
			}
		}
	}

	const size_t sent = link.SendIso(pending_.data(), pending_.size() / packetSize * packetSize);
	pending_.erase(pending_.begin(), pending_.begin() + sent);
	sentBytes_ += sent;
}
