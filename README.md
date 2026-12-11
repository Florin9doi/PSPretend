# PSPretend

**Turn your PC into a PSP accessory.** PSPretend simulates the PSP's 1seg and T-DMB TV tuners, camera
with microphone, and GPS receiver over an ordinary USB cable.

Plug the PSP into the PC, start the accessory's application on the PSP, and PSPretend acts as the
accessory. It looks at the USB vendor and product IDs to tell which one the PSP is waiting for:

| Accessory | ID | What it does | On a real PSP |
|---|---|---|---|
| T-DMB tuner | `054C:039E` | Generated TV channels and radio stations | 🟢 |
| 1seg tuner | `054C:02CA` | Generated channels. Needs `--1seg-keys` | 🟢 |
| Camera | `054C:0282` | Video and stills of a test pattern or a JPEG file. The microphone beeps every second | 🟢 |
| GPS receiver | `054C:0283` | A fixed position and made-up satellites | 🟢 |

The PSP also needs help to accept a PC at all, see below.

## Building

Needs CMake, a C++17 compiler, libusb 1.0 and libjpeg (`libusb-1.0-0-dev` and `libjpeg-dev` on
Debian and Ubuntu).

```
cmake -S . -B build
cmake --build build
ctest --test-dir build
```

Let your user access the PSP, then plug it in again:

```
sudo cp 70-psp-usb-accessory.rules /etc/udev/rules.d/
sudo udevadm control --reload
```

## Running

```
build/psp-usb-accessory -v
```

`-v` shows the descriptors and every command the PSP sends.

`--lead 500` sends channels 500 ms ahead of their clock, so that late data isn't heard (300 is the
default). `--steady` sends empty packets when there's no data, so that the USB link is never idle.

`--gps 35.6586,139.7454,40` sets the GPS position: latitude, longitude and altitude in meters.

`--picture photo.jpg` is what the camera sees.

`--1seg-keys FILE` gives the 1seg tuner its keys. The PSP encrypts the session key with a key that
real tuners have built in, so without it the tuner can't send anything the PSP could decrypt. The
file is the 1024-byte key table, or your own PSP's `oneseg_core.prx` from firmware 6.61, decrypted.
The keys aren't included here.

`--test` changes the DMB TV channels, to find what a PSP has trouble with:

| | |
|---|---|
| `null` | Only null packets |
| `novideo` | No video |
| `noaudio` | No audio |
| `plain` | A flat grey picture, so the video is very simple and small |
| `nofill` | No null packets, so there's less data |

## The PSP refuses the accessory

A PSP turns an accessory away if the other side reads its descriptors before the handshake, and every
PC operating system does that. libusb can't prevent it, because it happens before a program can
open the device. [docs/usb-protocol.md](docs/usb-protocol.md#the-power-flag) has the details. There
are two ways round it:

**A PSP plugin** (`psp-plugin`), for custom firmware based on 6.60. It changes one instruction of
`usb.prx` and one of `usbacc.prx` in memory, and leaves alone any that isn't what it expects. Build it with
[PSPSDK](https://github.com/pspdev/pspdev) (`make`), copy `pc_usb_accessory.prx` to the memory
stick's `seplugins` folder and enable it the way your custom firmware wants, for the XMB and games.
After a PC has been connected, a real accessory may get no power until USB is restarted or the plugin
is disabled.

**A Linux kernel module** (`linux-module`), for an unmodified PSP. It does the handshake before the
kernel reads the descriptors. It's for x86-64, and a mistake in it can crash the PC. It **can't work
in a virtual machine** with ordinary USB passthrough, because the host has read the descriptors by
then.

```
make -C linux-module
sudo insmod linux-module/psp_acc_auth.ko port=1-2
```

The port is the PSP's name in `/sys/bus/usb/devices`. Plug the PSP in again afterwards, and look for
"PSP accessory handshake" in `dmesg`.

## License

GPL 2.0 or later. The AES code in `src/aes` comes from OpenBSD and is in the public domain.
