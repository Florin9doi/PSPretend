// SPDX-License-Identifier: GPL-2.0-or-later
#include "Session.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

enum {
	// bmRequestType: vendor, to an interface.
	VENDOR_IN = 0xC1,
	VENDOR_OUT = 0x41,
	REQUEST_AUTH = 1,

	CONTROL_TIMEOUT_MS = 1000,
	BULK_TIMEOUT_MS = 100,
	// The drivers ask for this much at a time.
	BULK_PACKET = 64,
	AUTH_RETRY_US = 1000000,
	ATTACH_RETRY_US = 4000000,

	// Enough audio under way for the time it takes to encode a picture.
	MIC_TRANSFERS = 8,
	MIC_PACKETS = 8,
};

Session::Session(libusb_context *ctx, libusb_device_handle *handle, std::unique_ptr<Accessory> accessory)
	: ctx_(ctx), handle_(handle), accessory_(std::move(accessory)) {}

Session::~Session() {
	StopIsoOut();
	StopMicTransfers();
	StopReadingCommands();
	// libusb still owns a transfer that didn't come back, so leak it rather than free it.
	if (interrupt_ && !interruptBusy_) {
		libusb_free_transfer(interrupt_);
	}
	for (IsoTransfer &iso : isoTransfers_) {
		if (!iso.busy) {
			libusb_free_transfer(iso.transfer);
		}
	}
	for (IsoTransfer &iso : micTransfers_) {
		if (!iso.busy) {
			libusb_free_transfer(iso.transfer);
		}
	}
	for (int interface : claimed_) {
		libusb_release_interface(handle_, interface);
	}
	libusb_close(handle_);
}

bool Session::FindEndpoints() {
	libusb_config_descriptor *config;
	if (libusb_get_active_config_descriptor(libusb_get_device(handle_), &config) < 0) {
		return false;
	}
	for (int i = 0; i < config->bNumInterfaces; i++) {
		const libusb_interface &interface = config->interface[i];
		for (int a = 0; a < interface.num_altsetting; a++) {
			const libusb_interface_descriptor &alt = interface.altsetting[a];
			// A camera application can have the microphone's USB audio interfaces as well.
			const bool vendor = alt.bInterfaceClass == LIBUSB_CLASS_VENDOR_SPEC;
			for (int e = 0; e < alt.bNumEndpoints; e++) {
				const libusb_endpoint_descriptor &ep = alt.endpoint[e];
				const int type = ep.bmAttributes & LIBUSB_TRANSFER_TYPE_MASK;
				const bool in = (ep.bEndpointAddress & LIBUSB_ENDPOINT_IN) != 0;
				if (g_verbose) {
					printf("Interface %d alt %d: endpoint %02x, attributes %02x, %d bytes, interval %d\n",
						alt.bInterfaceNumber, alt.bAlternateSetting, ep.bEndpointAddress, ep.bmAttributes, ep.wMaxPacketSize, ep.bInterval);
				}
				const Endpoint found{ alt.bInterfaceNumber, alt.bAlternateSetting, ep.bEndpointAddress, ep.wMaxPacketSize & 0x7FF, ep.bInterval };
				if (type == LIBUSB_TRANSFER_TYPE_INTERRUPT && in && commands_.interface < 0) {
					commands_ = found;
				} else if (type == LIBUSB_TRANSFER_TYPE_ISOCHRONOUS && !in && vendor && iso_.interface < 0) {
					iso_ = found;
				} else if (type == LIBUSB_TRANSFER_TYPE_ISOCHRONOUS && !in && alt.bInterfaceClass == LIBUSB_CLASS_AUDIO && mic_.interface < 0) {
					mic_ = found;
				} else if (type == LIBUSB_TRANSFER_TYPE_BULK && !in && vendor && bulk_.interface < 0) {
					bulk_ = found;
				}
			}
		}
	}
	for (int i = 0; i < config->bNumInterfaces; i++) {
		const libusb_interface_descriptor &alt = config->interface[i].altsetting[0];
		if (alt.bInterfaceNumber != commands_.interface && alt.bInterfaceClass == LIBUSB_CLASS_VENDOR_SPEC) {
			replyInterface_ = alt.bInterfaceNumber;
			break;
		}
	}
	libusb_free_config_descriptor(config);
	return true;
}

bool Session::Claim(int interface) {
	if (std::find(claimed_.begin(), claimed_.end(), interface) != claimed_.end()) {
		return true;
	}
	const int result = libusb_claim_interface(handle_, interface);
	if (result < 0) {
		fprintf(stderr, "Can't claim interface %d: %s\n", interface, libusb_error_name(result));
		return false;
	}
	claimed_.push_back(interface);
	return true;
}

bool Session::Open() {
	libusb_set_auto_detach_kernel_driver(handle_, 1);
	int configuration = 0;
	if (libusb_get_configuration(handle_, &configuration) < 0) {
		return false;
	}
	if (configuration == 0 && libusb_set_configuration(handle_, 1) < 0) {
		return false;
	}
	if (!FindEndpoints()) {
		return false;
	}
	// The microphone on its own has no driver interface of its own to reply to, only USB audio.
	if (commands_.interface < 0 || (replyInterface_ < 0 && mic_.interface < 0)) {
		fprintf(stderr, "The PSP doesn't have the accessory interfaces\n");
		return false;
	}
	return ReadCommands();
}

bool Session::ReadCommands() {
	if (!Claim(commands_.interface) || (replyInterface_ >= 0 && !Claim(replyInterface_)) || (iso_.interface >= 0 && !Claim(iso_.interface)) ||
		(bulk_.interface >= 0 && !Claim(bulk_.interface))) {
		return false;
	}
	// This also keeps the operating system from using the PSP as a sound card.
	if (mic_.interface >= 0 && !Claim(mic_.interface)) {
		mic_ = Endpoint();
	}

	if (!interrupt_) {
		interrupt_ = libusb_alloc_transfer(0);
	}
	libusb_fill_interrupt_transfer(interrupt_, handle_, commands_.address, interruptBuffer_, sizeof(interruptBuffer_), &OnInterrupt, this, 0);
	const int result = libusb_submit_transfer(interrupt_);
	if (result < 0) {
		fprintf(stderr, "Can't read commands: %s\n", libusb_error_name(result));
		return false;
	}
	interruptBusy_ = true;
	return true;
}

void Session::StopReadingCommands() {
	if (!interruptBusy_) {
		return;
	}
	libusb_cancel_transfer(interrupt_);
	for (int i = 0; i < 100 && interruptBusy_; i++) {
		PumpEvents(10);
	}
}

// The PSP only hands the accessory to the application after this.
void Session::Authenticate() {
	const uint64_t now = NowUs();
	if (now < nextAuthUs_) {
		return;
	}
	nextAuthUs_ = now + AUTH_RETRY_US;
	if (!Handshake()) {
		return;
	}
	authenticated_ = true;
	printf("The PSP accepted the %s\n", accessory_->Name());
	if (accessory_->NeedsAttach()) {
		Attach(false);
		attachAgainUs_ = NowUs() + ATTACH_RETRY_US;
	}
}

// Makes the PSP's drivers attach again, which they do for every SET_CONFIGURATION. With unconfigure,
// it does what a real accessory does: the handshake before the configuration.
void Session::Attach(bool unconfigure) {
	StopIsoOut();
	StopMicTransfers();
	StopReadingCommands();
	if (interruptBusy_ || gone_) {
		return;
	}
	// The operating system doesn't allow it while anything is claimed.
	for (int interface : claimed_) {
		libusb_release_interface(handle_, interface);
	}
	claimed_.clear();
	if (unconfigure) {
		int result = libusb_set_configuration(handle_, -1);
		if (result < 0) {
			fprintf(stderr, "Can't unconfigure the PSP: %s\n", libusb_error_name(result));
		} else {
			Handshake();
		}
	}
	const int result = libusb_set_configuration(handle_, 1);
	if (result < 0) {
		fprintf(stderr, "Can't configure the PSP: %s\n", libusb_error_name(result));
	} else if (g_verbose) {
		printf("Attached the PSP's driver again\n");
	}
	if (!ReadCommands()) {
		gone_ = true;
	}
}

bool Session::Handshake() {
	uint8_t answer = 0xFF;
	int result = libusb_control_transfer(handle_, VENDOR_IN, REQUEST_AUTH, accessory_->HandshakeBits(), commands_.interface, &answer, 1, CONTROL_TIMEOUT_MS);
	if (result == LIBUSB_ERROR_NO_DEVICE) {
		gone_ = true;
		return false;
	}
	if (result != 1 || answer != 0) {
		if (!refusalShown_) {
			refusalShown_ = true;
			if (result != 1) {
				fprintf(stderr, "The handshake failed: %s. Trying again.\n", result < 0 ? libusb_error_name(result) : "no answer");
			} else {
				fprintf(stderr, "The PSP refused the accessory (%d). Trying again.\n"
					"It does that once a PC has read its descriptors, see \"The PSP refuses the accessory\" in README.md.\n", answer);
			}
		}
		return false;
	}

	// The driver keeps these 8 bytes for sceUsbAccGetInfo.
	uint8_t info[8];
	accessory_->GetInfo(info);
	result = libusb_control_transfer(handle_, VENDOR_OUT, REQUEST_AUTH, 0, commands_.interface, info, sizeof(info), CONTROL_TIMEOUT_MS);
	if (result < 0) {
		fprintf(stderr, "Sending the accessory info failed: %s\n", libusb_error_name(result));
	}
	return true;
}

void Session::PumpEvents(int ms) {
	timeval tv{ 0, ms * 1000 };
	libusb_handle_events_timeout_completed(ctx_, &tv, nullptr);
}

bool Session::Run() {
	if (!authenticated_) {
		Authenticate();
	}
	PumpEvents(5);
	if (attachAgainUs_ && !gotCommand_ && !gone_ && NowUs() >= attachAgainUs_) {
		attachAgainUs_ = 0;
		printf("No commands yet, trying the handshake before the configuration\n");
		Attach(true);
	}
	// The callbacks only queue commands, because handling one takes synchronous transfers.
	while (!queue_.empty() && !gone_) {
		const Command command = std::move(queue_.front());
		queue_.pop_front();
		accessory_->OnCommand(command, *this);
	}
	if (authenticated_ && !gone_) {
		accessory_->Tick(NowUs(), *this);
		if (streaming_) {
			if (g_steady && !isoFormat_.shortPackets) {
				SendEmpty();
			}
			if (g_verbose) {
				Report();
			}
		}
	}
	return !gone_;
}

void LIBUSB_CALL Session::OnInterrupt(libusb_transfer *transfer) {
	Session *session = (Session *)transfer->user_data;
	session->interruptBusy_ = false;
	if (transfer->status == LIBUSB_TRANSFER_CANCELLED) {
		return;
	}
	if (transfer->status != LIBUSB_TRANSFER_COMPLETED) {
		session->gone_ = true;
		return;
	}

	const uint8_t *data = transfer->buffer;
	const int size = transfer->actual_length;
	if (size < 4 || size < 4 + data[3]) {
		fprintf(stderr, "Ignoring a bad command (%d bytes)\n", size);
	} else {
		if (g_verbose) {
			const bool mic = (data[0] | (data[1] << 8)) == ACC_BIT_MIC;
			printf("%s %02x:", mic ? "Microphone command" : "Command", data[2]);
			for (int i = 0; i < data[3]; i++) {
				printf(" %02x", data[4 + i]);
			}
			printf("\n");
		}
		session->gotCommand_ = true;
		const uint16_t bits = (uint16_t)(data[0] | (data[1] << 8));
		if (bits & session->accessory_->HandshakeBits()) {
			session->queue_.push_back(Command{ data[2], std::vector<uint8_t>(data + 4, data + 4 + data[3]), bits });
		}
	}

	if (libusb_submit_transfer(transfer) < 0) {
		session->gone_ = true;
	} else {
		session->interruptBusy_ = true;
	}
}

bool Session::Reply(uint8_t command, const uint8_t *data, size_t size) {
	return Request(command, 0, data, size);
}

bool Session::Request(uint8_t request, uint16_t value, const uint8_t *data, size_t size) {
	if (replyInterface_ < 0) {
		return false;
	}
	const int result = libusb_control_transfer(handle_, VENDOR_OUT, request, value, replyInterface_, (uint8_t *)data, (uint16_t)size, CONTROL_TIMEOUT_MS);
	if (result == LIBUSB_ERROR_NO_DEVICE) {
		gone_ = true;
	}
	if (result < 0) {
		fprintf(stderr, "Request %02x failed: %s\n", request, libusb_error_name(result));
	}
	return result >= 0;
}

bool Session::StartIsoOut(const IsoFormat &format) {
	if (iso_.interface < 0) {
		fprintf(stderr, "The PSP has no isochronous OUT endpoint\n");
		return false;
	}
	const int result = libusb_set_interface_alt_setting(handle_, iso_.interface, iso_.altSetting);
	if (result < 0) {
		fprintf(stderr, "Can't select alternate setting %d: %s\n", iso_.altSetting, libusb_error_name(result));
		return false;
	}
	isoFormat_ = format;
	if (isoFormat_.packetSize == 0) {
		isoFormat_.packetSize = iso_.packetSize;
	}
	if ((int)isoFormat_.packetSize > iso_.packetSize) {
		fprintf(stderr, "The endpoint only takes %d bytes per packet, not %zu\n", iso_.packetSize, isoFormat_.packetSize);
		return false;
	}
	// An accessory uses the same format every time.
	if (isoTransfers_.empty()) {
		for (int i = 0; i < isoFormat_.transfers; i++) {
			isoTransfers_.push_back({ this, libusb_alloc_transfer(isoFormat_.packetsPerTransfer),
				std::vector<uint8_t>(isoFormat_.packetsPerTransfer * isoFormat_.packetSize), false });
		}
	}
	streaming_ = true;
	reportUs_ = NowUs();
	lastIsoUs_ = 0;
	isoPackets_ = isoIdle_ = paceUs_ = pacePackets_ = isoErrorsShown_ = 0;
	return true;
}

void Session::StopIsoOut() {
	if (!streaming_) {
		return;
	}
	streaming_ = false;
	for (IsoTransfer &iso : isoTransfers_) {
		if (iso.busy) {
			libusb_cancel_transfer(iso.transfer);
		}
	}
	auto busy = [&] {
		return std::any_of(isoTransfers_.begin(), isoTransfers_.end(), [](const IsoTransfer &iso) { return iso.busy; });
	};
	for (int i = 0; i < 100 && busy(); i++) {
		PumpEvents(10);
	}
	if (!gone_) {
		libusb_set_interface_alt_setting(handle_, iso_.interface, 0);
	}
	if (isoErrors_) {
		fprintf(stderr, "%llu isochronous errors\n", (unsigned long long)isoErrors_);
		isoErrors_ = 0;
	}
}

int Session::IsoIntervalUs() const {
	const bool fullSpeed = libusb_get_device_speed(libusb_get_device(handle_)) <= LIBUSB_SPEED_FULL;
	return (fullSpeed ? 1000 : 125) << std::clamp(iso_.interval - 1, 0, 15);
}

void Session::ResetInterface() {
	StopIsoOut();
	if (!gone_ && replyInterface_ >= 0) {
		libusb_set_interface_alt_setting(handle_, replyInterface_, 0);
	}
}

bool Session::StartMic() {
	if (mic_.interface < 0) {
		fprintf(stderr, "The PSP has no microphone endpoint\n");
		return false;
	}
	const int result = libusb_set_interface_alt_setting(handle_, mic_.interface, mic_.altSetting);
	if (result < 0) {
		fprintf(stderr, "Can't open the microphone: %s\n", libusb_error_name(result));
		return false;
	}
	if (micTransfers_.empty()) {
		for (int i = 0; i < MIC_TRANSFERS; i++) {
			micTransfers_.push_back({ this, libusb_alloc_transfer(MIC_PACKETS),
				std::vector<uint8_t>(MIC_PACKETS * mic_.packetSize), false });
		}
	}
	micStreaming_ = true;
	return true;
}

// Returns false if it wasn't streaming.
bool Session::StopMicTransfers() {
	if (!micStreaming_) {
		return false;
	}
	micStreaming_ = false;
	for (IsoTransfer &iso : micTransfers_) {
		if (iso.busy) {
			libusb_cancel_transfer(iso.transfer);
		}
	}
	auto busy = [&] {
		return std::any_of(micTransfers_.begin(), micTransfers_.end(), [](const IsoTransfer &iso) { return iso.busy; });
	};
	for (int i = 0; i < 100 && busy(); i++) {
		PumpEvents(10);
	}
	if (g_verbose) {
		printf("Sent %llu microphone packets, %llu bytes, %llu errors\n", (unsigned long long)micPackets_,
			(unsigned long long)micBytes_, (unsigned long long)micErrors_);
	}
	micPackets_ = micBytes_ = micErrors_ = 0;
	return true;
}

void Session::StopMic() {
	StopMicTransfers();
	if (mic_.interface >= 0 && !gone_) {
		const int result = libusb_set_interface_alt_setting(handle_, mic_.interface, 0);
		if (result < 0) {
			fprintf(stderr, "Can't close the microphone: %s\n", libusb_error_name(result));
		}
	}
}

int Session::MicRoom() const {
	if (!micStreaming_ || gone_) {
		return 0;
	}
	return std::any_of(micTransfers_.begin(), micTransfers_.end(), [](const IsoTransfer &iso) { return !iso.busy; }) ? MIC_PACKETS : 0;
}

bool Session::SendMic(const std::vector<uint8_t> &data, const std::vector<int> &lengths) {
	const auto iso = std::find_if(micTransfers_.begin(), micTransfers_.end(), [](const IsoTransfer &iso) { return !iso.busy; });
	if (iso == micTransfers_.end() || lengths.size() != MIC_PACKETS || data.size() > iso->buffer.size()) {
		return false;
	}
	memcpy(iso->buffer.data(), data.data(), data.size());
	libusb_fill_iso_transfer(iso->transfer, handle_, mic_.address, iso->buffer.data(), (int)data.size(), MIC_PACKETS, &OnMic, &*iso, 0);
	for (int i = 0; i < MIC_PACKETS; i++) {
		iso->transfer->iso_packet_desc[i].length = (unsigned int)lengths[i];
	}
	const int result = libusb_submit_transfer(iso->transfer);
	if (result < 0) {
		if (result == LIBUSB_ERROR_NO_DEVICE) {
			gone_ = true;
		}
		if (micErrors_++ == 0) {
			fprintf(stderr, "Can't send audio: %s\n", libusb_error_name(result));
		}
		return false;
	}
	iso->busy = true;
	return true;
}

void LIBUSB_CALL Session::OnMic(libusb_transfer *transfer) {
	IsoTransfer *iso = (IsoTransfer *)transfer->user_data;
	iso->busy = false;
	if (transfer->status == LIBUSB_TRANSFER_NO_DEVICE) {
		iso->session->gone_ = true;
	} else if (transfer->status == LIBUSB_TRANSFER_COMPLETED) {
		for (int i = 0; i < transfer->num_iso_packets; i++) {
			const libusb_iso_packet_descriptor &packet = transfer->iso_packet_desc[i];
			if (packet.status == LIBUSB_TRANSFER_COMPLETED) {
				iso->session->micPackets_++;
				iso->session->micBytes_ += packet.actual_length;
			} else {
				iso->session->micErrors_++;
			}
		}
	} else if (transfer->status != LIBUSB_TRANSFER_CANCELLED) {
		iso->session->micErrors_++;
	}
}

size_t Session::SendBulk(const uint8_t *data, size_t size) {
	if (bulk_.interface < 0) {
		fprintf(stderr, "The PSP has no bulk OUT endpoint\n");
		return size;
	}
	size_t sent = 0;
	while (sent < size && !gone_) {
		const int length = (int)std::min(size - sent, (size_t)BULK_PACKET);
		int done = 0;
		const int result = libusb_bulk_transfer(handle_, bulk_.address, (uint8_t *)data + sent, length, &done, BULK_TIMEOUT_MS);
		sent += done;
		if (result < 0) {
			if (result == LIBUSB_ERROR_NO_DEVICE) {
				gone_ = true;
			} else if (result == LIBUSB_ERROR_PIPE) {
				libusb_clear_halt(handle_, bulk_.address);
			}
			if (result != LIBUSB_ERROR_TIMEOUT) {
				fprintf(stderr, "Can't send data: %s\n", libusb_error_name(result));
			}
			break;
		}
	}
	return sent;
}

size_t Session::SendIso(const uint8_t *data, size_t size) {
	if (!streaming_ || gone_) {
		return 0;
	}
	size_t sent = 0;
	for (IsoTransfer &iso : isoTransfers_) {
		const size_t packetSize = isoFormat_.packetSize;
		const size_t left = isoFormat_.shortPackets ? size - sent : (size - sent) / packetSize * packetSize;
		const int bytes = (int)std::min(left, isoFormat_.packetsPerTransfer * packetSize);
		const int packets = (int)((bytes + packetSize - 1) / packetSize);
		if (packets == 0) {
			break;
		}
		if (iso.busy) {
			continue;
		}
		memcpy(iso.buffer.data(), data + sent, bytes);
		libusb_fill_iso_transfer(iso.transfer, handle_, iso_.address, iso.buffer.data(), bytes, packets, &OnIso, &iso, 0);
		libusb_set_iso_packet_lengths(iso.transfer, (unsigned int)packetSize);
		iso.transfer->iso_packet_desc[packets - 1].length = (unsigned int)(bytes - (packets - 1) * packetSize);
		const int result = libusb_submit_transfer(iso.transfer);
		if (result < 0) {
			if (result == LIBUSB_ERROR_NO_DEVICE) {
				gone_ = true;
			}
			if (isoErrors_++ == 0) {
				fprintf(stderr, "Can't send data: %s\n", libusb_error_name(result));
			}
			break;
		}
		if (IsoInFlight() == 0) {
			isoIdle_++;
		}
		iso.busy = true;
		isoPackets_ += packets;
		sent += bytes;
	}
	return sent;
}

int Session::IsoInFlight() const {
	return (int)std::count_if(isoTransfers_.begin(), isoTransfers_.end(), [](const IsoTransfer &iso) { return iso.busy; });
}

// Empty packets, enough that the endpoint doesn't go idle before the next call. The PSP skips them.
void Session::SendEmpty() {
	for (IsoTransfer &iso : isoTransfers_) {
		if (gone_ || IsoInFlight() >= 4) {
			return;
		}
		if (iso.busy) {
			continue;
		}
		libusb_fill_iso_transfer(iso.transfer, handle_, iso_.address, iso.buffer.data(), 0, isoFormat_.packetsPerTransfer, &OnIso, &iso, 0);
		libusb_set_iso_packet_lengths(iso.transfer, 0);
		if (libusb_submit_transfer(iso.transfer) < 0) {
			isoErrors_++;
			return;
		}
		iso.busy = true;
	}
}

void Session::Report() {
	const uint64_t now = NowUs();
	if (now - reportUs_ < 5000000) {
		return;
	}
	reportUs_ = now;
	if (micStreaming_) {
		printf("Microphone: %llu packets, %llu bytes, %llu errors so far\n", (unsigned long long)micPackets_,
			(unsigned long long)micBytes_, (unsigned long long)micErrors_);
	}
	printf("Sent %llu packets, %llu errors, idle %llu times, %.2f ms per packet\n", (unsigned long long)isoPackets_,
		(unsigned long long)(isoErrors_ - isoErrorsShown_), (unsigned long long)isoIdle_,
		pacePackets_ ? paceUs_ / 1000.0 / pacePackets_ : 0.0);
	isoErrorsShown_ = isoErrors_;
	isoPackets_ = isoIdle_ = paceUs_ = pacePackets_ = 0;
}

void LIBUSB_CALL Session::OnIso(libusb_transfer *transfer) {
	IsoTransfer *iso = (IsoTransfer *)transfer->user_data;
	iso->busy = false;
	const uint64_t now = NowUs();
	Session *session = iso->session;
	if (session->lastIsoUs_) {
		session->paceUs_ += now - session->lastIsoUs_;
		session->pacePackets_ += transfer->num_iso_packets;
	}
	// The time to the next one only says something if that was already waiting.
	session->lastIsoUs_ = session->IsoInFlight() > 0 ? now : 0;
	if (transfer->status == LIBUSB_TRANSFER_NO_DEVICE) {
		iso->session->gone_ = true;
	} else if (transfer->status == LIBUSB_TRANSFER_COMPLETED) {
		for (int i = 0; i < transfer->num_iso_packets; i++) {
			if (transfer->iso_packet_desc[i].status != LIBUSB_TRANSFER_COMPLETED) {
				iso->session->isoErrors_++;
			}
		}
	} else if (transfer->status != LIBUSB_TRANSFER_CANCELLED) {
		iso->session->isoErrors_++;
	}
}
