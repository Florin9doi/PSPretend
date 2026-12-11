// SPDX-License-Identifier: GPL-2.0-or-later
#include "GpsAccessory.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

enum : uint8_t {
	GPS_START = 0x01,
	GPS_STOP = 0x02,
	GPS_SERIAL_DATA = 0x03,
	GPS_SET_BAUD = 0x04,
};

// SiRF binary messages.
enum : uint8_t {
	SIRF_NAVIGATION = 0x02,
	SIRF_TRACKER = 0x04,
	SIRF_ACK = 0x0B,
	SIRF_GEODETIC = 0x29,
};

enum {
	SIRF_OVERHEAD = 8,
	SIRF_MAX_PAYLOAD = 0x3FF,
	TRACKER_CHANNELS = 12,
};

static const uint64_t FIX_INTERVAL_US = 1000000;
static const double PI = 3.14159265358979323846;

// Made up, but spread over the sky like real ones.
static const struct { uint8_t id; int azimuth, elevation, signal; } satellites[] = {
	{ 2, 35, 62, 44 }, { 5, 80, 28, 38 }, { 10, 130, 45, 41 }, { 12, 178, 74, 46 },
	{ 15, 220, 33, 39 }, { 21, 262, 51, 42 }, { 24, 300, 18, 33 }, { 29, 345, 40, 40 },
};

static void Put8(std::vector<uint8_t> &out, int value) {
	out.push_back((uint8_t)value);
}

static void Put16(std::vector<uint8_t> &out, int value) {
	Put8(out, value >> 8);
	Put8(out, value);
}

static void Put32(std::vector<uint8_t> &out, int64_t value) {
	Put16(out, (int)((uint32_t)value >> 16));
	Put16(out, (int)((uint32_t)value & 0xFFFF));
}

void GpsAccessory::GetInfo(uint8_t info[8]) const {
	// A VID and PID, and two version numbers. These are the ones usbcam.prx knows a peripheral by.
	// usbgps.prx needs byte 5 to be 0x10, and byte 3 to be below 0x16: from that version on, the
	// receiver has to confirm commands on the second bulk endpoint.
	static const uint8_t bytes[8] = { 0x4C, 0x05, 0x5B, 0x02, 0x01, 0x10, 0x01, 0x00 };
	memcpy(info, bytes, sizeof(bytes));
}

void GpsAccessory::OnCommand(const Command &command, Link &link) {
	switch (command.id) {
	case GPS_START:
		printf("GPS started: %.5f, %.5f\n", g_latitude, g_longitude);
		running_ = true;
		received_.clear();
		pending_.clear();
		nextFixUs_ = NowUs();
		break;
	case GPS_STOP:
		printf("GPS stopped\n");
		running_ = false;
		pending_.clear();
		break;
	case GPS_SERIAL_DATA:
		// The first byte says if there's more to come.
		if (command.payload.size() > 1) {
			Receive(command.payload.data() + 1, command.payload.size() - 1);
		}
		break;
	case GPS_SET_BAUD:
		// There's no serial port to set up.
		break;
	default:
		printf("Unknown GPS command %02x (%zu bytes)\n", command.id, command.payload.size());
		break;
	}
}

void GpsAccessory::Receive(const uint8_t *data, size_t size) {
	received_.insert(received_.end(), data, data + size);
	while (received_.size() >= SIRF_OVERHEAD) {
		const size_t length = (received_[2] << 8) | received_[3];
		if (received_[0] != 0xA0 || received_[1] != 0xA2 || length == 0 || length > SIRF_MAX_PAYLOAD) {
			received_.erase(received_.begin());
			continue;
		}
		if (received_.size() < length + SIRF_OVERHEAD) {
			break;
		}
		unsigned int sum = 0;
		for (size_t i = 0; i < length; i++) {
			sum += received_[4 + i];
		}
		const uint8_t *end = &received_[4 + length];
		if ((sum & 0x7FFF) != (unsigned int)((end[0] << 8) | end[1]) || end[2] != 0xB0 || end[3] != 0xB3) {
			received_.erase(received_.begin());
			continue;
		}
		OnMessage(&received_[4], length);
		received_.erase(received_.begin(), received_.begin() + length + SIRF_OVERHEAD);
	}
}

void GpsAccessory::OnMessage(const uint8_t *data, size_t size) {
	if (g_verbose) {
		printf("SiRF message %02x, %zu bytes\n", data[0], size);
	}
	// The PSP waits for this after every message it sends. There's nothing to do for them: they set
	// the receiver up and load satellite orbits. One asks for the orbits (0x93), and no answer but
	// this means that there aren't any.
	AddMessage({ SIRF_ACK, data[0] });
}

void GpsAccessory::AddMessage(const std::vector<uint8_t> &message) {
	unsigned int sum = 0;
	for (uint8_t b : message) {
		sum += b;
	}
	Put16(pending_, 0xA0A2);
	Put16(pending_, (int)message.size());
	pending_.insert(pending_.end(), message.begin(), message.end());
	Put16(pending_, sum & 0x7FFF);
	Put16(pending_, 0xB0B3);
}

// What a receiver with a fix says every second.
void GpsAccessory::AddNavigation() {
	const time_t now = time(nullptr);
	tm utc{};
	gmtime_r(&now, &utc);
	// GPS time started in 1980 and has no leap seconds, 18 so far.
	const int64_t gps = (int64_t)now - 315964800 + 18;
	const int week = (int)(gps / 604800);
	const int64_t second = gps % 604800;
	const int count = (int)(sizeof(satellites) / sizeof(satellites[0]));

	std::vector<uint8_t> m;
	uint32_t used = 0;
	for (const auto &sat : satellites) {
		used |= 1u << (sat.id - 1);
	}

	// Earth-centered coordinates on the WGS84 ellipsoid.
	const double a = 6378137.0;
	const double e2 = 0.00669437999014;
	const double lat = g_latitude * PI / 180;
	const double lon = g_longitude * PI / 180;
	const double n = a / sqrt(1 - e2 * sin(lat) * sin(lat));
	Put8(m, SIRF_NAVIGATION);
	Put32(m, llround((n + g_altitude) * cos(lat) * cos(lon)));
	Put32(m, llround((n + g_altitude) * cos(lat) * sin(lon)));
	Put32(m, llround((n * (1 - e2) + g_altitude) * sin(lat)));
	Put16(m, 0);  // Velocity.
	Put16(m, 0);
	Put16(m, 0);
	Put8(m, 4);  // A 3D fix from four satellites or more.
	Put8(m, 5);  // HDOP, 1.0.
	Put8(m, 0);
	Put16(m, week % 1024);
	Put32(m, second * 100);
	Put8(m, count);
	for (int i = 0; i < TRACKER_CHANNELS; i++) {
		Put8(m, i < count ? satellites[i].id : 0);
	}
	AddMessage(m);

	m.clear();
	Put8(m, SIRF_TRACKER);
	Put16(m, week % 1024);
	Put32(m, second * 100);
	Put8(m, TRACKER_CHANNELS);
	for (int i = 0; i < TRACKER_CHANNELS; i++) {
		const bool tracked = i < count;
		Put8(m, tracked ? satellites[i].id : 0);
		Put8(m, tracked ? satellites[i].azimuth * 2 / 3 : 0);
		Put8(m, tracked ? satellites[i].elevation * 2 : 0);
		Put16(m, tracked ? 0xBF : 0);
		for (int j = 0; j < 10; j++) {
			Put8(m, tracked ? satellites[i].signal : 0);
		}
	}
	AddMessage(m);

	m.clear();
	Put8(m, SIRF_GEODETIC);
	Put16(m, 0);  // Valid.
	Put16(m, 4);  // As above.
	Put16(m, week);
	Put32(m, second * 1000);
	Put16(m, utc.tm_year + 1900);
	Put8(m, utc.tm_mon + 1);
	Put8(m, utc.tm_mday);
	Put8(m, utc.tm_hour);
	Put8(m, utc.tm_min);
	Put16(m, utc.tm_sec * 1000);
	Put32(m, used);
	Put32(m, llround(g_latitude * 1e7));
	Put32(m, llround(g_longitude * 1e7));
	Put32(m, llround(g_altitude * 100));  // Above the ellipsoid.
	Put32(m, llround(g_altitude * 100));  // Above sea level.
	Put8(m, 21);  // WGS84.
	// The speed and heading, then error estimates, all zero.
	m.resize(88);
	Put8(m, count);
	Put8(m, 5);
	Put8(m, 0);
	AddMessage(m);
}

void GpsAccessory::Tick(uint64_t nowUs, Link &link) {
	if (!running_) {
		return;
	}
	if (nowUs >= nextFixUs_) {
		nextFixUs_ = nowUs + FIX_INTERVAL_US;
		// The PSP stops reading for a while at times. It doesn't need old positions after that.
		if (pending_.size() < 1024) {
			AddNavigation();
		}
	}
	if (!pending_.empty()) {
		const size_t sent = link.SendBulk(pending_.data(), pending_.size());
		pending_.erase(pending_.begin(), pending_.begin() + sent);
	}
}
