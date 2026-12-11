// SPDX-License-Identifier: GPL-2.0-or-later
// Plays the part of a PSP USB accessory. The PSP is the USB device, so the PC is the host.
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>

#include <libusb.h>

#include "Accessory.h"
#include "Session.h"

static volatile std::sig_atomic_t g_quit = 0;

static void OnSignal(int) {
	g_quit = 1;
}

// Opens the first PSP that's waiting for an accessory we can be.
static std::unique_ptr<Session> FindPsp(libusb_context *ctx, bool *reported) {
	libusb_device **list;
	const ssize_t count = libusb_get_device_list(ctx, &list);
	if (count < 0) {
		return nullptr;
	}
	std::unique_ptr<Session> session;
	bool found = false;
	for (ssize_t i = 0; i < count && !session; i++) {
		libusb_device_descriptor desc;
		if (libusb_get_device_descriptor(list[i], &desc) < 0) {
			continue;
		}
		const AccessoryType *type = FindAccessoryType(desc.idVendor, desc.idProduct);
		if (!type) {
			continue;
		}
		found = true;
		if (!*reported) {
			printf("Found a PSP waiting for a %s (%04x:%04x)%s\n", type->name, desc.idVendor, desc.idProduct,
				type->create ? "" : ", which isn't supported yet");
		}
		if (!type->create) {
			continue;
		}
		libusb_device_handle *handle;
		const int result = libusb_open(list[i], &handle);
		if (result < 0) {
			if (!*reported) {
				fprintf(stderr, "Can't open it: %s%s\n", libusb_error_name(result),
					result == LIBUSB_ERROR_ACCESS ? " (install the udev rule, see README.md)" : "");
			}
			continue;
		}
		session = std::make_unique<Session>(ctx, handle, type->create());
		if (!session->Open()) {
			session.reset();
		}
	}
	*reported = found && !session;
	libusb_free_device_list(list, 1);
	return session;
}

static bool SetTvTest(const char *name) {
	static const struct { const char *name; TvTest test; } tests[] = {
		{ "null", TvTest::NULL_PACKETS },
		{ "novideo", TvTest::NO_VIDEO },
		{ "noaudio", TvTest::NO_AUDIO },
		{ "plain", TvTest::PLAIN },
		{ "nofill", TvTest::NO_FILL },
	};
	for (const auto &test : tests) {
		if (!strcmp(test.name, name)) {
			g_tvTest = test.test;
			return true;
		}
	}
	return false;
}

static bool SetPosition(const char *text) {
	return sscanf(text, "%lf,%lf,%lf", &g_latitude, &g_longitude, &g_altitude) >= 2 &&
		g_latitude >= -90 && g_latitude <= 90 && g_longitude >= -180 && g_longitude <= 180;
}

int main(int argc, char *argv[]) {
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose")) {
			g_verbose = true;
		} else if (!strcmp(argv[i], "--test") && i + 1 < argc && SetTvTest(argv[i + 1])) {
			i++;
		} else if (!strcmp(argv[i], "--lead") && i + 1 < argc) {
			g_leadMs = std::max(0, atoi(argv[++i]));
		} else if (!strcmp(argv[i], "--steady")) {
			g_steady = true;
		} else if (!strcmp(argv[i], "--1seg-keys") && i + 1 < argc) {
			if (!LoadOneSegKeys(argv[++i])) {
				return 1;
			}
		} else if (!strcmp(argv[i], "--gps") && i + 1 < argc && SetPosition(argv[i + 1])) {
			i++;
		} else if (!strcmp(argv[i], "--picture") && i + 1 < argc) {
			g_picture = argv[++i];
		} else {
			printf("Usage: %s [-v] [--test null|novideo|noaudio|plain|nofill] [--lead MS] [--steady]\n"
				"    [--1seg-keys FILE] [--gps LATITUDE,LONGITUDE[,ALTITUDE]] [--picture FILE.jpg]\n", argv[0]);
			return strcmp(argv[i], "--help") ? 1 : 0;
		}
	}
	setvbuf(stdout, nullptr, _IOLBF, 0);
	std::signal(SIGINT, OnSignal);
	std::signal(SIGTERM, OnSignal);

	libusb_context *ctx;
	const int result = libusb_init(&ctx);
	if (result < 0) {
		fprintf(stderr, "libusb: %s\n", libusb_error_name(result));
		return 1;
	}

	printf("Waiting for a PSP\n");
	bool reported = false;
	while (!g_quit) {
		std::unique_ptr<Session> session = FindPsp(ctx, &reported);
		if (session) {
			while (!g_quit && session->Run()) {
			}
			printf("The PSP is gone\n");
			session.reset();
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
	}
	libusb_exit(ctx);
	return 0;
}
