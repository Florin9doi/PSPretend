// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

// The accessory's bit in the handshake and in every command.
enum : uint16_t {
	ACC_BIT_MIC = 0x0001,
	ACC_BIT_CAMERA = 0x0002,
	ACC_BIT_GPS = 0x0004,
	ACC_BIT_TUNER = 0x0008,  // Both DMB and 1seg.
};

struct Command {
	uint8_t id;
	std::vector<uint8_t> payload;
	// Which of the PSP's drivers it's from.
	uint16_t bits = 0;
};

// How to send isochronous data.
struct IsoFormat {
	// 0 for the endpoint's own size.
	size_t packetSize = 0;
	// Sends what doesn't fill a packet as a short one, which ends a camera frame.
	bool shortPackets = false;
	// How much to have under way at a time.
	int transfers = 16;
	int packetsPerTransfer = 4;
};

// What an accessory can do to the PSP. Only call it from Accessory's methods.
class Link {
public:
	virtual ~Link() {}
	// Answers the last command, where the answer is a request with the command's number.
	virtual bool Reply(uint8_t command, const uint8_t *data, size_t size) = 0;
	// Any other vendor request to the accessory's driver.
	virtual bool Request(uint8_t request, uint16_t value, const uint8_t *data, size_t size) = 0;
	// Opens the isochronous OUT endpoint, by selecting the alternate setting that has it.
	virtual bool StartIsoOut(const IsoFormat &format = IsoFormat()) = 0;
	virtual void StopIsoOut() = 0;
	// Queues data. Returns how many bytes it took.
	virtual size_t SendIso(const uint8_t *data, size_t size) = 0;
	virtual size_t IsoPacketSize() const = 0;
	// The time from one packet to the next.
	virtual int IsoIntervalUs() const = 0;
	// Opens the microphone's isochronous OUT endpoint.
	virtual bool StartMic() = 0;
	// Closes it, even if it's not open: that's how the PSP knows that a stop command worked.
	virtual void StopMic() = 0;
	// How many packets of audio SendMic takes now, one per millisecond. 0 if it's busy.
	virtual int MicRoom() const = 0;
	// Queues as many packets as MicRoom says, one after the other in data. Returns false on errors.
	virtual bool SendMic(const std::vector<uint8_t> &data, const std::vector<int> &lengths) = 0;
	// Selects alternate setting 0 again, which makes a driver forget a transfer.
	virtual void ResetInterface() = 0;
	// Sends data to the first bulk OUT endpoint, in packets of up to 64 bytes. Waits for a PSP that
	// isn't ready, but not long. Returns how many bytes it took.
	virtual size_t SendBulk(const uint8_t *data, size_t size) = 0;
};

class Accessory {
public:
	virtual ~Accessory() {}
	virtual const char *Name() const = 0;
	// What commands to this accessory have set.
	virtual uint16_t Bit() const = 0;
	// The handshake needs the bits of every driver the application started.
	virtual uint16_t HandshakeBits() const { return Bit(); }
	// What sceUsbAccGetInfo returns.
	virtual void GetInfo(uint8_t info[8]) const { memset(info, 0, 8); }
	// True if the driver reads the accessory info when it's attached. Then that has to happen again,
	// because the operating system configured the PSP before the handshake.
	virtual bool NeedsAttach() const { return false; }
	virtual void OnCommand(const Command &command, Link &link) = 0;
	// Called every few milliseconds once the PSP has accepted the accessory.
	virtual void Tick(uint64_t nowUs, Link &link) = 0;
};

struct AccessoryType {
	uint16_t vid;
	uint16_t pid;
	const char *name;
	// Null if the PSP application is known, but the accessory isn't simulated yet.
	std::unique_ptr<Accessory> (*create)();
};

const AccessoryType *FindAccessoryType(uint16_t vid, uint16_t pid);

uint64_t NowUs();
extern bool g_verbose;

// What to leave out of the TV streams, to find what a PSP has trouble with (--test).
enum class TvTest { ALL, NULL_PACKETS, NO_VIDEO, NO_AUDIO, PLAIN, NO_FILL };
extern TvTest g_tvTest;

// How far ahead of its clock a channel is sent.
extern int g_leadMs;
// Keeps the isochronous endpoint busy with empty packets when there's no data.
extern bool g_steady;

// The 1seg tuner's key table, 64 keys of 16 bytes (--1seg-keys). Empty if not given.
extern std::vector<uint8_t> g_oneSegKeys;
bool LoadOneSegKeys(const char *path);
// Where the GPS receiver is, in degrees and meters (--gps).
extern double g_latitude;
extern double g_longitude;
extern double g_altitude;
// A JPEG file the camera sees (--picture). Empty for the test pattern.
extern std::string g_picture;
