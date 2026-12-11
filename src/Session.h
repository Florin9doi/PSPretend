// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <deque>
#include <list>
#include <memory>
#include <vector>

#include <libusb.h>

#include "Accessory.h"

// One connection to a PSP, from when it shows up to when it's unplugged or turns USB off.
class Session : public Link {
public:
	Session(libusb_context *ctx, libusb_device_handle *handle, std::unique_ptr<Accessory> accessory);
	~Session();

	// Finds the interfaces and claims them.
	bool Open();
	// Runs for a few milliseconds. Returns false when the PSP is gone.
	bool Run();

	bool Reply(uint8_t command, const uint8_t *data, size_t size) override;
	bool Request(uint8_t request, uint16_t value, const uint8_t *data, size_t size) override;
	bool StartIsoOut(const IsoFormat &format) override;
	void StopIsoOut() override;
	size_t SendIso(const uint8_t *data, size_t size) override;
	size_t IsoPacketSize() const override { return isoFormat_.packetSize; }
	int IsoIntervalUs() const override;
	void ResetInterface() override;
	bool StartMic() override;
	void StopMic() override;
	int MicRoom() const override;
	bool SendMic(const std::vector<uint8_t> &data, const std::vector<int> &lengths) override;
	size_t SendBulk(const uint8_t *data, size_t size) override;

private:
	struct Endpoint {
		int interface = -1;
		int altSetting = 0;
		uint8_t address = 0;
		int packetSize = 0;
		int interval = 1;
	};
	struct IsoTransfer {
		Session *session;
		libusb_transfer *transfer;
		std::vector<uint8_t> buffer;
		bool busy;
	};

	bool FindEndpoints();
	bool Claim(int interface);
	void Authenticate();
	bool Handshake();
	bool ReadCommands();
	void StopReadingCommands();
	void Attach(bool unconfigure);
	void PumpEvents(int ms);
	void SendEmpty();
	bool StopMicTransfers();
	void Report();
	int IsoInFlight() const;

	static void LIBUSB_CALL OnInterrupt(libusb_transfer *transfer);
	static void LIBUSB_CALL OnIso(libusb_transfer *transfer);
	static void LIBUSB_CALL OnMic(libusb_transfer *transfer);

	libusb_context *ctx_;
	libusb_device_handle *handle_;
	std::unique_ptr<Accessory> accessory_;

	// The accessory interface: the handshake and commands.
	Endpoint commands_;
	// The interface of the accessory's own driver, which replies have to go to.
	int replyInterface_ = -1;
	Endpoint iso_;
	Endpoint bulk_;
	// The microphone's, a USB audio interface.
	Endpoint mic_;
	IsoFormat isoFormat_;
	std::vector<int> claimed_;

	libusb_transfer *interrupt_ = nullptr;
	uint8_t interruptBuffer_[64]{};
	bool interruptBusy_ = false;

	std::list<IsoTransfer> isoTransfers_;
	bool streaming_ = false;
	std::list<IsoTransfer> micTransfers_;
	bool micStreaming_ = false;
	uint64_t micErrors_ = 0;
	uint64_t micPackets_ = 0;
	uint64_t micBytes_ = 0;
	uint64_t isoErrors_ = 0;
	// Since the last report.
	uint64_t isoPackets_ = 0;
	uint64_t isoIdle_ = 0;
	uint64_t isoErrorsShown_ = 0;
	uint64_t reportUs_ = 0;
	// Packets sent back to back, and how long they took.
	uint64_t paceUs_ = 0;
	uint64_t pacePackets_ = 0;
	uint64_t lastIsoUs_ = 0;

	bool gone_ = false;
	bool authenticated_ = false;
	bool gotCommand_ = false;
	// When to attach the driver again if there's been no command, 0 for never.
	uint64_t attachAgainUs_ = 0;
	bool refusalShown_ = false;
	uint64_t nextAuthUs_ = 0;
	std::deque<Command> queue_;
};
