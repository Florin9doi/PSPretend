// SPDX-License-Identifier: GPL-2.0-or-later
#include "Accessory.h"

#include <chrono>

#include "CameraAccessory.h"
#include "DmbAccessory.h"
#include "GpsAccessory.h"
#include "Microphone.h"
#include "OneSegAccessory.h"

bool g_verbose = false;
int g_leadMs = 300;
bool g_steady = false;
double g_latitude = 48.8584;
double g_longitude = 2.2945;
double g_altitude = 35.0;
std::string g_picture;

// The PSP application picks the product ID when it turns USB on, so it says which accessory it's
// waiting for. To add one, write an Accessory and list it here.
static const AccessoryType accessoryTypes[] = {
	{ 0x054C, 0x039E, "T-DMB tuner", []() -> std::unique_ptr<Accessory> { return std::make_unique<DmbAccessory>(); } },
	{ 0x054C, 0x02CA, "1seg tuner", []() -> std::unique_ptr<Accessory> { return std::make_unique<OneSegAccessory>(); } },
	{ 0x054C, 0x0282, "camera", []() -> std::unique_ptr<Accessory> { return std::make_unique<CameraAccessory>(); } },
	{ 0x054C, 0x0283, "GPS receiver", []() -> std::unique_ptr<Accessory> { return std::make_unique<GpsAccessory>(); } },
	{ 0x054C, 0x025B, "microphone", []() -> std::unique_ptr<Accessory> { return std::make_unique<MicAccessory>(); } },
};

const AccessoryType *FindAccessoryType(uint16_t vid, uint16_t pid) {
	for (const AccessoryType &type : accessoryTypes) {
		if (type.vid == vid && type.pid == pid) {
			return &type;
		}
	}
	return nullptr;
}

uint64_t NowUs() {
	using namespace std::chrono;
	return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}
