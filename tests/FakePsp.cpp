// SPDX-License-Identifier: GPL-2.0-or-later
// The part of libusb that the program uses, with a simulated PSP behind it. The PSP's side is
// what the firmware's drivers do: it sends the commands below, checks what it gets and unplugs
// itself. FAKE_PSP_PID is the product ID, so which accessory it's waiting for.
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <thread>
#include <vector>

#include <libusb.h>
#include <jpeglib.h>

#include "../src/aes/rijndael.h"

#ifndef FAKE_PSP_PID
#define FAKE_PSP_PID 0x039E
#endif

#if FAKE_PSP_PID == 0x02CA
enum { ISO_PACKET = 0xC0, BITS = 8 };
#elif FAKE_PSP_PID == 0x0282
enum { ISO_PACKET = 0x380, BITS = 2 };
#elif FAKE_PSP_PID == 0x0283
enum { ISO_PACKET = 0x200, BITS = 4 };
#elif FAKE_PSP_PID == 0x025B
enum { ISO_PACKET = 0x200, BITS = 1 };
#else
enum { ISO_PACKET = 0x200, BITS = 8 };
#endif

static int dummy;
static libusb_device *const device = (libusb_device *)&dummy;

static void Fail(const char *what) {
	fprintf(stderr, "FAILED: %s\n", what);
	_Exit(1);
}

#define CHECK(x) do { if (!(x)) { Fail(#x); } } while (false)

struct Step {
	std::vector<uint8_t> command;
	// The answer's size, 0 for none.
	size_t reply;
	// How long to stream for before the next step.
	int streamMs;
	char kind;
};

// What the PSP sends over the serial port in the GPS test.
#define SIRF_POLL 0xA0, 0xA2, 0x00, 0x03, 0x93, 0x00, 0x00, 0x00, 0x93, 0xB0, 0xB3

// Accessory bits, command, length, payload.
static std::vector<Step> steps = {
#if FAKE_PSP_PID == 0x02CA
	{ { 8, 0, 0x08, 0 }, 1, 0, 0 },
	{ { 8, 0, 0x0A, 0 }, 2, 0, 0 },
	{ { 8, 0, 0x05, 0 }, 2, 0, 0 },
	{ { 8, 0, 0x04, 0 }, 10, 0, 'S' },
	// The session key is encrypted with key 3, filled in by MakeKeys().
	{ { 8, 0, 0x09, 17, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, 2, 0, 0 },
	{ { 8, 0, 0x03, 1, 0 }, 2, 0, 0 },
	{ { 8, 0, 0x01, 0 }, 0, 2000, '1' },
	{ { 8, 0, 0xFF, 0 }, 18, 0, 0 },
	{ { 8, 0, 0x02, 0 }, 0, 0, 0 },
	// A channel with nothing on it.
	{ { 8, 0, 0x03, 1, 62 }, 2, 0, 0 },
	{ { 8, 0, 0x01, 0 }, 0, 300, 'E' },
	{ { 8, 0, 0x02, 0 }, 0, 0, 0 },
#elif FAKE_PSP_PID == 0x0282
	{ { 2, 0, 0x2B, 0 }, 4, 0, 0 },
	{ { 3, 0, 0x09, 0 }, 2, 0, 0 },
	// 480x272, 30 frames per second, up to 0x5000 bytes each.
	{ { 2, 0, 0x01, 0x20, 2, 7, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x50, 0, 0, 0, 0 }, 0, 2000, 'V' },
	{ { 2, 0, 0xA4, 1, 0x80 }, 0, 100, 0x20 },
	{ { 2, 0, 0x05, 1, 0x1C }, 0, 100, 0x20 },
	// The microphone: 44100 Hz.
	{ { 1, 0, 0x02, 0 }, 0, 100, 'Q' },
	{ { 1, 0, 0x01, 14, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 0, 44, 0 }, 0, 1000, 'M' },
	{ { 1, 0, 0x02, 0 }, 0, 100, 'Q' },
	{ { 2, 0, 0x02, 0 }, 0, 0, 0 },
	// 640x480, up to 0x10000 bytes.
	{ { 2, 0, 0x03, 0x14, 0x00, 0x00, 0x01, 0x00, 8, 1, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, 0, 1000, 'P' },
	{ { 2, 0, 0x04, 0 }, 0, 0, 0 },
	// Too small to fit anything: there must be no picture.
	{ { 2, 0, 0x03, 0x14, 0x10, 0x00, 0x00, 0x00, 8, 1, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, 0, 300, 'E' },
#elif FAKE_PSP_PID == 0x0283
	{ { 4, 0, 0x04, 8, 0x0B, 0, 0, 0, 0, 0, 0, 0x40 }, 0, 0, 0x20 },
	{ { 4, 0, 0x01, 0 }, 0, 0, 0x20 },
	// A whole message, then one in two parts with a bad one before it.
	{ { 4, 0, 0x03, 12, 0, SIRF_POLL }, 0, 100, 'A' },
	{ { 4, 0, 0x03, 8, 1, 0xA0, 0xA2, 0x00, 0x01, 0x10, 0xA0, 0xA2 }, 0, 0, 0x20 },
	{ { 4, 0, 0x03, 10, 0, 0x00, 0x03, 0x93, 0x00, 0x00, 0x00, 0x93, 0xB0, 0xB3 }, 0, 100, 'A' },
	{ { 4, 0, 0x03, 1, 0 }, 0, 2600, 'G' },
	{ { 4, 0, 0x02, 0 }, 0, 0, 0 },
	{ { 4, 0, 0x03, 1, 0 }, 0, 1500, 'E' },
#elif FAKE_PSP_PID == 0x025B
	// The microphone on its own: stop first, as Skype does, then 44100 Hz and 11025 Hz.
	{ { 1, 0, 0x02, 0 }, 0, 100, 'Q' },
	{ { 1, 0, 0x01, 14, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 0, 44, 0 }, 0, 1000, 'M' },
	{ { 1, 0, 0x02, 0 }, 0, 100, 'Q' },
	{ { 1, 0, 0x01, 14, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 0, 11, 0 }, 0, 1000, 'L' },
	{ { 1, 0, 0x02, 0 }, 0, 100, 'Q' },
#else
	{ { 8, 0, 0x09, 0 }, 2, 0, 0 },
	// Scanning: 181280 kHz.
	{ { 8, 0, 0x04, 4, 0x00, 0x02, 0xC4, 0x20 }, 2, 0, 0 },
	{ { 8, 0, 0x0A, 0 }, 0, 1000, 'F' },
	{ { 8, 0, 0x0B, 0 }, 0, 0, 0 },
	// A frequency with nothing on it.
	{ { 8, 0, 0x04, 4, 0x00, 0x02, 0xC4, 0x21 }, 2, 0, 0 },
	{ { 8, 0, 0x0A, 0 }, 0, 300, 'N' },
	{ { 8, 0, 0x0B, 0 }, 0, 0, 0 },
	// TV.
	{ { 8, 0, 0x03, 6, 0x00, 0x02, 0xC4, 0x20, 1, 1 }, 2, 0, 0 },
	{ { 8, 0, 0x01, 0 }, 0, 3000, 'T' },
	{ { 8, 0, 0xFD, 0 }, 26, 0, 0 },
	{ { 8, 0, 0x02, 0 }, 0, 0, 0 },
	// Radio: 183008 kHz.
	{ { 8, 0, 0x03, 6, 0x00, 0x02, 0xCA, 0xE0, 1, 0 }, 2, 0, 0 },
	{ { 8, 0, 0x01, 0 }, 0, 2000, 'R' },
	{ { 8, 0, 0x02, 0 }, 0, 0, 0 },
#endif
};

static size_t step = 0;
static bool waiting = false;
static bool authenticated = false;
static int altSetting = 0;
static int claims = 0;
static bool gotInfo = false;
// The GPS and microphone drivers only see the info if they're attached after the handshake.
static bool attached = FAKE_PSP_PID != 0x0283 && FAKE_PSP_PID != 0x025B;
static int authTries = 0;
static std::chrono::steady_clock::time_point stepUntil;
static libusb_transfer *interruptTransfer;
static std::deque<std::pair<libusb_transfer *, bool>> iso;
static std::deque<std::pair<libusb_transfer *, bool>> micIso;
static int micAlt = -1;
static size_t micBytes = 0;
static std::vector<uint8_t> received;
// Where each bulk or isochronous packet in it ends.
static std::vector<size_t> packetEnds;

static const uint8_t sessionKey[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };

// Writes a made-up key table to test-keys.bin, for --1seg-keys.
static bool MakeKeys() {
#if FAKE_PSP_PID == 0x02CA
	uint8_t keys[1024];
	for (int i = 0; i < 1024; i++) {
		keys[i] = i < 16 ? 0 : (uint8_t)(i * 7 + (i >> 8));
	}
	FILE *file = fopen("test-keys.bin", "wb");
	CHECK(file && fwrite(keys, 1, sizeof(keys), file) == sizeof(keys));
	fclose(file);
	rijndael_ctx ctx;
	rijndael_set_key(&ctx, keys + 3 * 16, 128);
	rijndael_encrypt(&ctx, sessionKey, &steps[4].command[5]);
#endif
	return true;
}
static const bool madeKeys = MakeKeys();

// Returns the size of a JPEG picture, or fails.
static std::pair<int, int> CheckJpeg(const uint8_t *data, size_t size) {
	jpeg_decompress_struct info;
	jpeg_error_mgr error;
	info.err = jpeg_std_error(&error);
	jpeg_create_decompress(&info);
	jpeg_mem_src(&info, data, size);
	CHECK(jpeg_read_header(&info, TRUE) == JPEG_HEADER_OK);
	jpeg_start_decompress(&info);
	std::vector<uint8_t> row(info.output_width * 3);
	while (info.output_scanline < info.output_height) {
		JSAMPROW rows = row.data();
		jpeg_read_scanlines(&info, &rows, 1);
	}
	CHECK(jpeg_finish_decompress(&info) && error.num_warnings == 0);
	const std::pair<int, int> result(info.output_width, info.output_height);
	jpeg_destroy_decompress(&info);
	return result;
}

static size_t PacketStart(size_t i) { return i == 0 ? 0 : packetEnds[i - 1]; }

// Puts frames together like usbcam.prx's 08004f04. Returns how many.
static int CheckVideo() {
	std::vector<uint8_t> frame;
	size_t total = 0;
	int frames = 0;
	for (size_t i = 0; i < packetEnds.size(); i++) {
		const uint8_t *p = &received[PacketStart(i)];
		const size_t size = packetEnds[i] - PacketStart(i);
		CHECK(size > 0);
		if (size >= 10 && !memcmp(p, "\xFF\xD8\xFF\xFE", 4)) {
			CHECK(frame.empty());
			total = p[6] | (p[7] << 8) | (p[8] << 16);
			CHECK(total <= 0x5000);
		}
		frame.insert(frame.end(), p, p + size);
		CHECK(frame.size() <= total);
		if (size < 0x380) {
			CHECK(frame.size() == total);
			CHECK(frame.size() % 4 == 0);
			CHECK(CheckJpeg(frame.data(), frame.size()) == std::make_pair(480, 272));
			frames++;
			frame.clear();
		}
	}
	return frames;
}

// Returns the IDs of the SiRF messages.
static std::vector<uint8_t> CheckSirf() {
	std::vector<uint8_t> ids;
	for (size_t i = 0; i < received.size();) {
		CHECK(i + 8 <= received.size() && received[i] == 0xA0 && received[i + 1] == 0xA2);
		const size_t length = (received[i + 2] << 8) | received[i + 3];
		CHECK(i + 8 + length <= received.size());
		int sum = 0;
		for (size_t j = 0; j < length; j++) {
			sum += received[i + 4 + j];
		}
		const uint8_t *m = &received[i + 4];
		CHECK(((m[length] << 8) | m[length + 1]) == (sum & 0x7FFF) && m[length + 2] == 0xB0 && m[length + 3] == 0xB3);
		ids.push_back(m[0]);
		// The sizes usbgps.prx insists on.
		switch (m[0]) {
		case 0x02: CHECK(length == 0x29 && (m[0x13] & 7) == 4); break;
		case 0x04: CHECK(length == 0xBC); break;
		case 0x0B: CHECK(length == 2 && m[1] == 0x93); break;
		case 0x29:
			CHECK(length == 0x5B);
			CHECK((int32_t)((uint32_t)m[0x17] << 24 | m[0x18] << 16 | m[0x19] << 8 | m[0x1A]) == -123000000);
			CHECK((m[0x1B] << 24 | m[0x1C] << 16 | m[0x1D] << 8 | m[0x1E]) == 456000000);
			CHECK((m[0x0B] << 8 | m[0x0C]) >= 2024 && m[0x58] == 8);
			break;
		default: Fail("unknown SiRF message");
		}
		i += length + 8;
	}
	return ids;
}

static void CheckReceived(char kind, int ms) {
	printf("[PSP] %c: %zu bytes in %d ms\n", kind, received.size(), ms);
#if FAKE_PSP_PID == 0x039E
	CHECK(received.size() % 0x200 == 0);
#endif
	switch (kind) {
	case ' ':
		break;
	case 'E':
		CHECK(received.empty());
		break;
	case '1':
	{
		CHECK(received.size() % 192 == 0);
		uint8_t iv[16];
		memcpy(iv, sessionKey, 16);
		rijndael_ctx ctx;
		rijndael_set_key(&ctx, sessionKey, 128);
		int pictures = 0;
		for (size_t i = 0; i < received.size(); i += 192) {
			uint8_t packet[192];
			for (int j = 0; j < 192; j += 16) {
				rijndael_decrypt(&ctx, &received[i + j], packet + j);
				for (int k = 0; k < 16; k++) {
					packet[j + k] ^= iv[k];
				}
				memcpy(iv, &received[i + j], 16);
			}
			CHECK(packet[0] == 0x47 && !packet[188] && !packet[189] && !packet[190] && !packet[191]);
			pictures += (((packet[1] & 0x1F) << 8) | packet[2]) == 0x0181;
		}
		CHECK(pictures > 50);
		break;
	}
	case 'V':
	{
		const int frames = CheckVideo();
		printf("[PSP] %d frames\n", frames);
		CHECK(frames >= 20 && frames <= 62);
		break;
	}
	case 'P':
	{
		CHECK(altSetting == 0 && packetEnds.size() > 2 && packetEnds[0] == 6);
		const size_t size = received[0] | (received[1] << 8) | (received[2] << 16);
		CHECK(size <= 0x10000 && received.size() == size + 6);
		CHECK(CheckJpeg(&received[6], size) == std::make_pair(640, 480));
		break;
	}
	case 'M':
		CHECK(micAlt == 1 && micBytes >= (size_t)ms * 80 && micBytes <= (size_t)ms * 95);
		break;
	case 'L':
		CHECK(micAlt == 1 && micBytes >= (size_t)ms * 20 && micBytes <= (size_t)ms * 24);
		break;
	case 'Q':
		CHECK(micAlt == 0 && micIso.empty());
		micBytes = 0;
		break;
	case 'A':
		CHECK(std::count(received.begin(), received.end(), 0x0B) > 0 && !CheckSirf().empty() && CheckSirf().back() == 0x0B);
		break;
	case 'G':
	{
		const std::vector<uint8_t> ids = CheckSirf();
		CHECK(std::count(ids.begin(), ids.end(), 0x29) >= 2 && std::count(ids.begin(), ids.end(), 0x29) <= 4);
		CHECK(std::count(ids.begin(), ids.end(), 0x0B) == 2);
		break;
	}
	case 'F':
		// A FIC frame every 10 ms, starting with an MCI FIG (type 0).
		CHECK(received.size() / 0x200 >= 80 && received.size() / 0x200 <= 110);
		for (size_t i = 0; i < received.size(); i += 0x200) {
			CHECK((received[i] >> 5) == 0);
		}
		break;
	case 'N':
		CHECK(received.size() / 0x200 >= 21 && std::all_of(received.begin(), received.end(), [](uint8_t b) { return b == 0; }));
		break;
	case 'T':
	{
		int pictures = 0;
		for (size_t i = 0; i + 188 <= received.size(); i += 188) {
			CHECK(received[i] == 0x47);
			pictures += (received[i + 1] & 0x1F) != 0x1F;
		}
		CHECK(pictures > 100);
		CHECK(received.size() >= (size_t)ms * 90 && received.size() <= (size_t)ms * 256);
		break;
	}
	case 'R':
		// Up to 300 ms ahead.
		for (size_t i = 0; i + 576 <= received.size(); i += 576) {
			CHECK(received[i] == 0xFF && (received[i + 1] & 0xFE) == 0xFC);
		}
		CHECK(received.size() >= (size_t)ms * 23 && received.size() <= (size_t)(ms + 300) * 26);
		break;
	}
}

extern "C" {

int LIBUSB_CALL libusb_init(libusb_context **ctx) { *ctx = nullptr; return 0; }
void LIBUSB_CALL libusb_exit(libusb_context *) {}
const char *LIBUSB_CALL libusb_error_name(int code) { return "error"; }

ssize_t LIBUSB_CALL libusb_get_device_list(libusb_context *, libusb_device ***list) {
	static libusb_device *devices[2] = { device, nullptr };
	*list = devices;
	return 1;
}
void LIBUSB_CALL libusb_free_device_list(libusb_device **, int) {}

int LIBUSB_CALL libusb_get_device_descriptor(libusb_device *, libusb_device_descriptor *desc) {
	*desc = {};
	desc->idVendor = 0x054C;
	desc->idProduct = FAKE_PSP_PID;
	return 0;
}

int LIBUSB_CALL libusb_open(libusb_device *, libusb_device_handle **handle) { *handle = (libusb_device_handle *)&dummy; return 0; }
void LIBUSB_CALL libusb_close(libusb_device_handle *) {}
libusb_device *LIBUSB_CALL libusb_get_device(libusb_device_handle *) { return device; }
int LIBUSB_CALL libusb_set_auto_detach_kernel_driver(libusb_device_handle *, int) { return 0; }
int LIBUSB_CALL libusb_get_configuration(libusb_device_handle *, int *config) { *config = 1; return 0; }
int LIBUSB_CALL libusb_set_configuration(libusb_device_handle *, int configuration) {
	CHECK(claims == 0 && !interruptTransfer);
	static int count = 0;
	// Only the second attempt works, the one that unconfigures it first.
	count++;
	if (configuration < 0) {
		CHECK(gotInfo);
		gotInfo = false;
	} else if (count == 3) {
		CHECK(gotInfo);
		attached = true;
	}
	return 0;
}
int LIBUSB_CALL libusb_claim_interface(libusb_device_handle *, int) { claims++; return 0; }
int LIBUSB_CALL libusb_release_interface(libusb_device_handle *, int) { claims--; return 0; }

int LIBUSB_CALL libusb_get_active_config_descriptor(libusb_device *, libusb_config_descriptor **config) {
	// The order isn't the one the program might expect.
	static libusb_endpoint_descriptor isoEp{}, intEp{}, bulkEps[2]{};
	isoEp.bEndpointAddress = 0x02;
	isoEp.bmAttributes = 0x05;
	isoEp.wMaxPacketSize = ISO_PACKET;
	isoEp.bInterval = 2;
	intEp.bEndpointAddress = 0x81;
	intEp.bmAttributes = 0x03;
	intEp.wMaxPacketSize = 0x40;
	static libusb_interface_descriptor dmb[2]{}, acc{};
	dmb[0].bInterfaceClass = dmb[1].bInterfaceClass = acc.bInterfaceClass = LIBUSB_CLASS_VENDOR_SPEC;
	(void)bulkEps;
#if FAKE_PSP_PID == 0x0282 || FAKE_PSP_PID == 0x0283
	bulkEps[0].bEndpointAddress = 0x01;
	bulkEps[1].bEndpointAddress = 0x03;
	bulkEps[0].bmAttributes = bulkEps[1].bmAttributes = 0x02;
	bulkEps[0].wMaxPacketSize = bulkEps[1].wMaxPacketSize = 0x40;
	dmb[0].bNumEndpoints = FAKE_PSP_PID == 0x0282 ? 1 : 2;
	dmb[0].endpoint = bulkEps;
#endif
	dmb[1].bAlternateSetting = 1;
	dmb[1].bNumEndpoints = FAKE_PSP_PID == 0x0283 ? 0 : 1;
	dmb[1].endpoint = &isoEp;
	acc.bInterfaceNumber = 1;
	acc.bNumEndpoints = 1;
	acc.endpoint = &intEp;
	static libusb_endpoint_descriptor micEp{};
	micEp.bEndpointAddress = 0x04;
	micEp.bmAttributes = 0x05;
	micEp.wMaxPacketSize = 0x80;
	micEp.bInterval = 1;
	static libusb_interface_descriptor mic[2]{};
	mic[0].bInterfaceClass = mic[1].bInterfaceClass = LIBUSB_CLASS_AUDIO;
	mic[0].bInterfaceNumber = mic[1].bInterfaceNumber = 2;
	mic[1].bAlternateSetting = 1;
	mic[1].bNumEndpoints = 1;
	mic[1].endpoint = &micEp;
	static libusb_interface interfaces[3]{};
	interfaces[2].altsetting = mic;
	interfaces[2].num_altsetting = 2;
	interfaces[0].altsetting = dmb;
	interfaces[0].num_altsetting = 2;
#if FAKE_PSP_PID == 0x025B
	// Only the accessory interface and the microphone's: USB audio control, then streaming.
	static libusb_interface_descriptor control{};
	control.bInterfaceClass = LIBUSB_CLASS_AUDIO;
	interfaces[0].altsetting = &control;
	interfaces[0].num_altsetting = 1;
#endif
	interfaces[1].altsetting = &acc;
	interfaces[1].num_altsetting = 1;
	static libusb_config_descriptor desc{};
	desc.bNumInterfaces = FAKE_PSP_PID == 0x0282 || FAKE_PSP_PID == 0x025B ? 3 : 2;
	desc.interface = interfaces;
	*config = &desc;
	return 0;
}
void LIBUSB_CALL libusb_free_config_descriptor(libusb_config_descriptor *) {}

int LIBUSB_CALL libusb_set_interface_alt_setting(libusb_device_handle *, int interface, int alt) {
	if (interface == 2) {
		micAlt = alt;
		return 0;
	}
	CHECK(interface == 0);
	altSetting = alt;
	return 0;
}

libusb_transfer *LIBUSB_CALL libusb_alloc_transfer(int packets) {
	return (libusb_transfer *)calloc(1, sizeof(libusb_transfer) + packets * sizeof(libusb_iso_packet_descriptor));
}
void LIBUSB_CALL libusb_free_transfer(libusb_transfer *transfer) { free(transfer); }

int LIBUSB_CALL libusb_submit_transfer(libusb_transfer *transfer) {
	if (transfer->type == LIBUSB_TRANSFER_TYPE_INTERRUPT) {
		CHECK(transfer->endpoint == 0x81 && !interruptTransfer);
		interruptTransfer = transfer;
	} else if (transfer->endpoint == 0x04) {
		CHECK(transfer->type == LIBUSB_TRANSFER_TYPE_ISOCHRONOUS && micAlt == 1);
		micIso.push_back({ transfer, false });
	} else {
		CHECK(transfer->type == LIBUSB_TRANSFER_TYPE_ISOCHRONOUS && transfer->endpoint == 0x02);
		CHECK(altSetting == 1);
		iso.push_back({ transfer, false });
	}
	return 0;
}

int LIBUSB_CALL libusb_bulk_transfer(libusb_device_handle *, unsigned char endpoint, unsigned char *data, int length, int *done, unsigned int) {
	CHECK(endpoint == 0x01 && length > 0 && length <= 0x40);
	// The second PSP packet in a hundred isn't taken in time.
	static int count = 0;
	if (++count % 100 == 2) {
		*done = 0;
		return LIBUSB_ERROR_TIMEOUT;
	}
	*done = length;
	received.insert(received.end(), data, data + length);
	packetEnds.push_back(received.size());
	return 0;
}

int LIBUSB_CALL libusb_clear_halt(libusb_device_handle *, unsigned char) { return 0; }
int LIBUSB_CALL libusb_get_device_speed(libusb_device *) { return LIBUSB_SPEED_FULL; }

int LIBUSB_CALL libusb_cancel_transfer(libusb_transfer *transfer) {
	if (transfer == interruptTransfer) {
		interruptTransfer = nullptr;
		transfer->status = LIBUSB_TRANSFER_CANCELLED;
		transfer->callback(transfer);
	}
	for (auto &entry : micIso) {
		if (entry.first == transfer) {
			entry.second = true;
		}
	}
	for (auto &entry : iso) {
		if (entry.first == transfer) {
			entry.second = true;
		}
	}
	return 0;
}

int LIBUSB_CALL libusb_control_transfer(libusb_device_handle *, uint8_t type, uint8_t request, uint16_t value, uint16_t index, unsigned char *data, uint16_t length, unsigned int) {
	// The handshake goes to the accessory interface, replies to the tuner's.
	CHECK(index == (request == 1 ? 1 : 0));
	if (type == 0xC1) {
		CHECK(request == 1 && length == 1);
#ifdef FAKE_PSP_REFUSES
		data[0] = 1;
		if (++authTries == 2) {
			raise(SIGTERM);
		}
#else
		// The camera application has started the microphone's driver too.
		const int needed = FAKE_PSP_PID == 0x0282 ? 3 : BITS;
		authenticated = (value & needed) == needed;
		data[0] = authenticated ? 0 : 1;
		authTries++;
#endif
		return 1;
	}
	CHECK(type == 0x41);
	if (request == 1) {
		CHECK(authenticated && length == 8);
		gotInfo = true;
		CHECK(FAKE_PSP_PID != 0x0283 || (data[5] == 0x10 && data[3] < 0x16));
		// usbmic.prx needs exactly these.
		static const uint8_t micInfo[8] = { 0x4C, 0x05, 0x5B, 0x02, 0x01, 0x10, 0x01, 0x00 };
		CHECK(FAKE_PSP_PID != 0x025B || memcmp(data, micInfo, 8) == 0);
		return length;
	}
	CHECK(waiting && step < steps.size() && length == steps[step].reply);
#if FAKE_PSP_PID == 0x0282
	CHECK(request == 9 && value == steps[step].command[2]);
#else
	CHECK(request == steps[step].command[2]);
#endif
	if (steps[step].kind == 'S') {
		// Channels 13 to 62 are bits 12 to 61. Tune to the first one that's on air.
		const uint64_t low = data[2] << 24 | data[3] << 16 | data[4] << 8 | data[5];
		const uint64_t high = data[6] << 24 | data[7] << 16 | data[8] << 8 | data[9];
		const uint64_t channels = (low & 0xFFFFFFFF) | high << 32;
		CHECK(channels && !(channels & 0xFFF) && !(channels >> 61));
		int channel = 1;
		while (!((channels >> (channel - 1)) & 1)) {
			channel++;
		}
		steps[5].command[4] = (uint8_t)channel;
	}
	if (length == 2 && request != 9 && FAKE_PSP_PID == 0x039E) {
		CHECK(data[0] == 0 && data[1] == 0);
	}
	waiting = false;
	step++;
	return length;
}

int LIBUSB_CALL libusb_handle_events_timeout_completed(libusb_context *, timeval *tv, int *) {
	static auto last = std::chrono::steady_clock::now();
	std::this_thread::sleep_for(std::chrono::microseconds(std::min<long>(tv->tv_usec, 2000)));
	const auto now = std::chrono::steady_clock::now();

	// One packet per 2 ms, or 1 ms for the camera.
	static double budget = 0;
	budget = std::min(budget + std::chrono::duration<double, std::milli>(now - last).count() / (FAKE_PSP_PID == 0x0282 ? 1 : 2), 16.0);
	last = now;
	while (!iso.empty() && (iso.front().second || budget >= iso.front().first->num_iso_packets)) {
		libusb_transfer *transfer = iso.front().first;
		const bool cancelled = iso.front().second;
		iso.pop_front();
		if (!cancelled) {
			budget -= transfer->num_iso_packets;
			for (int i = 0; i < transfer->num_iso_packets; i++) {
				const unsigned int length = transfer->iso_packet_desc[i].length;
				CHECK(FAKE_PSP_PID == 0x0282 ? (length > 0 && length <= ISO_PACKET) : length == (transfer->length ? ISO_PACKET : 0));
				transfer->iso_packet_desc[i].status = LIBUSB_TRANSFER_COMPLETED;
				packetEnds.push_back((packetEnds.empty() ? 0 : packetEnds.back()) + length);
			}
			received.insert(received.end(), transfer->buffer, transfer->buffer + transfer->length);
		}
		transfer->status = cancelled ? LIBUSB_TRANSFER_CANCELLED : LIBUSB_TRANSFER_COMPLETED;
		transfer->callback(transfer);
	}

	static double micBudget = 0;
	static auto micLast = now;
	micBudget = std::min(micBudget + std::chrono::duration<double, std::milli>(now - micLast).count(), 16.0);
	micLast = now;
	while (!micIso.empty() && (micIso.front().second || micBudget >= micIso.front().first->num_iso_packets)) {
		libusb_transfer *transfer = micIso.front().first;
		const bool cancelled = micIso.front().second;
		micIso.pop_front();
		if (!cancelled) {
			micBudget -= transfer->num_iso_packets;
			int total = 0;
			for (int i = 0; i < transfer->num_iso_packets; i++) {
				const int length = (int)transfer->iso_packet_desc[i].length;
				CHECK(length > 0 && length <= 0x80 && length % 2 == 0);
				total += length;
				transfer->iso_packet_desc[i].actual_length = length;
				transfer->iso_packet_desc[i].status = LIBUSB_TRANSFER_COMPLETED;
			}
			CHECK(total == transfer->length);
			micBytes += total;
		}
		transfer->status = cancelled ? LIBUSB_TRANSFER_CANCELLED : LIBUSB_TRANSFER_COMPLETED;
		transfer->callback(transfer);
	}

	if (!authenticated || !interruptTransfer || !attached) {
		return 0;
	}
	if (waiting) {
		const Step &current = steps[step];
		if (current.reply || now < stepUntil) {
			return 0;
		}
		if (current.kind) {
			CHECK(altSetting == 1 || FAKE_PSP_PID == 0x0282 || FAKE_PSP_PID == 0x0283 || FAKE_PSP_PID == 0x025B);
			CheckReceived(current.kind, current.streamMs);
		} else {
			CHECK(altSetting == 0);
			received.clear();
			packetEnds.clear();
		}
		waiting = false;
		step++;
	}

	libusb_transfer *transfer = interruptTransfer;
	interruptTransfer = nullptr;
	if (step == steps.size()) {
		// Unplug it.
		printf("[PSP] done\n");
		transfer->status = LIBUSB_TRANSFER_NO_DEVICE;
		transfer->callback(transfer);
		raise(SIGTERM);
		return 0;
	}
	const std::vector<uint8_t> &command = steps[step].command;
	memcpy(transfer->buffer, command.data(), command.size());
	transfer->actual_length = (int)command.size();
	transfer->status = LIBUSB_TRANSFER_COMPLETED;
	waiting = true;
	// Commands without an answer or data get a moment to take effect.
	stepUntil = now + std::chrono::milliseconds(std::max(steps[step].streamMs, 50));
	transfer->callback(transfer);
	return 0;
}

}  // extern "C"
