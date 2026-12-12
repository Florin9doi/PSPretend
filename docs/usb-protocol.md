# The PSP's USB accessory protocol

What goes over the wire between a PSP and a USB accessory, from the 6.60 firmware's `usb.prx`,
`usbacc.prx`, `usbdmb.prx`, `usb1seg.prx`, `usbcam.prx` and `usbgps.prx`. What the data means (FIC
frames, transport streams, JPEG) isn't covered.

**How sure this is.** The handshake and the T-DMB tuner's commands work on a real PSP, and its
descriptors were read from one. The 1seg tuner, camera and GPS receiver come from disassembly only.
Nothing has been compared with a capture of a real accessory. Guesses are marked as such.

## Roles

The PSP has only a USB device controller, so **the accessory is the host** and the PSP is the device.
Multi-byte fields are little-endian unless noted.

When an application wants an accessory, it starts the drivers it needs (`USBBusDriver`,
`USBAccBaseDriver`, and the accessory's own) and calls `sceUsbActivate(pid)`. The argument becomes
the USB product ID, so the VID/PID pair tells the host what the PSP is waiting for. The accessory
bit is what the two sides then use to name the accessory.

| VID:PID | Application | Accessory bit | Data endpoints |
|---|---|---|---|
| `054C:039E` | T-DMB tuner (`NPHW00011`) | `0x0008` | Isochronous OUT |
| `054C:02CA` | 1seg tuner | `0x0008` | Isochronous OUT |
| `054C:0282` | Camera | `0x0002` | Bulk OUT for stills, isochronous OUT for video |
| `054C:0283` | GPS receiver | `0x0004` | Two bulk OUT |
| `054C:025B` | Microphone (Skype, Talkman) | `0x0001` | Isochronous OUT, a USB audio class device |

The tuners' IDs come from their applications, the camera's and the GPS receiver's from PSPSDK, the
microphone's from the XMB's Skype (`skype_ve.prx`).

Both tuners have the same bit, so only the product ID tells them apart.

## Descriptors

`usb.prx` joins the interfaces of all the started drivers into one configuration and renumbers
interfaces and endpoints, so find them by type. This is a real PSP running the T-DMB application, at
full speed (the tuner driver has no high-speed descriptors):

```
Device         12 01 00 02 00 00 00 40  4C 05 9E 03 00 01 01 00  00 01
Configuration  09 02 32 00 02 01 00 C0 01
Interface 0    09 04 00 00 01 FF 00 00 02       accessory
  Endpoint     07 05 81 03 40 00 08             interrupt IN, 64 bytes, every 8 ms
Interface 1    09 04 01 00 00 FF 00 00 00       tuner, alternate setting 0: no endpoints
Interface 1    09 04 01 01 01 FF 00 00 00       tuner, alternate setting 1
  Endpoint     07 05 02 05 00 02 02             isochronous OUT, 512 bytes, every 2 ms
```

## Handshake

Until the handshake has succeeded, `sceUsbAccGetAuthStat` returns `0x80243701`. What the application
does about it varies. DMB and GPS wait. **1Seg disconnects at once** (`sceUsbDeactivate`, in
`oneseg_plugin.prx`) if it gets the error while the PSP is configured. A real accessory does the
handshake before `SET_CONFIGURATION`, so it never sees this, but a PC's operating system configures the
PSP first. The plugin removes the error: `usbacc.prx` `+0x64` is the instruction that picks it. Both requests are vendor requests to the accessory interface.

| | bmRequestType | bRequest | wValue | wIndex | Data |
|---|---|---|---|---|---|
| 1 | `C1` (IN) | 1 | accessory bits | accessory interface | 1 byte from the PSP: 0 accepted, 1 refused |
| 2 | `41` (OUT) | 1 | ignored | accessory interface | 8 bytes, which `sceUsbAccGetInfo` returns |

The PSP accepts if its accessory power is on (see below) and wValue includes every bit the running
drivers registered. An application that uses the camera and
its microphone runs both drivers, so it needs `0x0003`.

What a real accessory sends in the 8 bytes isn't known. `usbcam.prx` compares them with
`4C 05 5B 02 01 10 01 00`, so they look like a vendor ID, a product ID and two versions. The GPS
driver needs byte 5 to be `0x10`, and takes byte 3 as a version, see below.

Unplugging the cable undoes the handshake.

A driver's attach function runs on every `SET_CONFIGURATION` except to 0, and its detach function on
`SET_CONFIGURATION` to 0, which also clears the accessory info. `usbgps.prx` reads the info when it
attaches, and only then. A PC has configured the PSP before the handshake, so it has to send
`SET_CONFIGURATION` again after it.

### The power flag

This is what makes a PC different from an accessory. `usb.prx` keeps a flag for "accessory power is
on". It's set when USB is activated and whenever the cable is connected or disconnected. It's
**cleared, and the power switched off, if the PSP gets either of these before the handshake**:

- a standard `GET_DESCRIPTOR` request
- a `SET_CONFIGURATION` request

From then on, request 1 is always refused, until the cable is unplugged. So a real accessory must do
the handshake as the very first thing. Every PC operating system reads the device descriptor first,
before any program can open the device.

| In `usb.prx` | |
|---|---|
| `+0x39A4` | Call that turns the power off, on `GET_DESCRIPTOR` |
| `+0x70C4` | Call that turns the power off, on `SET_CONFIGURATION` |
| `+0x8AFC` | The function that does it; `+0x8B48` is the instruction that clears the flag |

The check doesn't happen after the handshake, so descriptors can be read then.

## Commands and replies

Once the handshake is done, the PSP sends commands on the interrupt IN endpoint:

| Offset | Size | |
|---|---|---|
| 0 | 2 | Accessory bit |
| 2 | 1 | Command |
| 3 | 1 | Payload length, up to `0x3C` |
| 4 | | Payload |

The host replies with a vendor request, `bmRequestType` `41` and the **command number as
`bRequest`**, with the reply as data. Its wIndex is the **accessory's own interface** (interface 1
above), not the one the commands come from. Sent to that one, it stalls. A reply that isn't to the last command is
ignored. The driver sends one command at a time, and waits for the reply for as long as the PSP is
connected. So every command that has a reply needs one.

That's how the tuners do it. The [camera](#camera) replies differently, and the
[GPS receiver](#gps-receiver) doesn't reply at all.

## T-DMB tuner

### Commands

| Command | Payload | Reply | |
|---|---|---|---|
| `01` | | none | Start the channel's stream |
| `02` | | none | Stop it |
| `03` | frequency in kHz (u32, **big-endian**), sub-channel (u8), type (u8: 1 TV, 0 radio) | status | Tune to a channel |
| `04` | frequency in kHz (u32, **big-endian**) | status | Tune for the FIC, when scanning |
| `05`–`07` | | status | Unknown |
| `08` | | 1 byte | Unknown |
| `09` | | 2 bytes | Firmware version |
| `0A` | | none | Start the FIC stream |
| `0B` | | none | Stop it |
| `F8` | u16, u16, u8 | status | Tuner firmware update. The host also reads the data with `C1`/`F8` |
| `F9` | up to `0x3B` bytes | status, data | Unknown |
| `FB` | any | status, data | Unknown |
| `FD` | | 26 bytes | Signal info, with no status before it |
| `F3`, `F4`, `FA`, `FC`, `FE` | | status, `F3` any | Unknown |

A status is a u16, 0 for success. The others become these errors:

| Status | Error | | Status | Error |
|---|---|---|---|---|
| `0081` | `80244108` | | `0882` | `80244185` |
| `0181` | `80244181` | | `1082` | `80244186` |
| `0182` | `80244182` | | `2082` | `80244187` |
| `0282` | `80244183` | | `0085` | `80244188` |
| `0482` | `80244184` | | other | `80244101` |

### Streaming

```mermaid
sequenceDiagram
    participant H as Host (tuner)
    participant P as PSP
    P->>H: interrupt IN: 08 00 03 06, frequency, sub-channel, type
    H->>P: control 41/03: 00 00
    P->>H: interrupt IN: 08 00 01 00
    H->>P: SET_INTERFACE, alternate setting 1
    loop up to once every 2 ms
        H->>P: isochronous OUT, 512 bytes
    end
    P->>H: interrupt IN: 08 00 02 00
    H->>P: SET_INTERFACE, alternate setting 0
```

Scanning is the same with commands `04`, `0A` and `0B`.

- `SET_INTERFACE` is the answer to a start or stop command.
- Every packet must be exactly 512 bytes. The driver ignores any other size, so send nothing when
  there's nothing to send.
- The most it can carry is 512 bytes every 2 ms, about 2 Mbit/s.
- The stream has no framing: for channels, the bytes just follow each other across packets. The
  program sends each FIC frame at the start of a packet of its own, padded with zeros (a guess).

## 1seg tuner

### Commands

| Command | Payload | Reply | |
|---|---|---|---|
| `01` | | none | Start the stream |
| `02` | | none | Stop it |
| `03` | UHF channel, 13 to 62 (u8) | status | Tune to a channel |
| `04` | | status, 8 bytes | Scan: which channels are on air |
| `05` | | status | Initialize the tuner |
| `08` | | 1 byte | The tuner module, 2 or 3 |
| `09` | key number (u8), session key (16 bytes) | status | Set the key |
| `0A` | | 2 bytes | Firmware version |
| `FC` | u8 | status | Set the bit error rate's period |
| `FD` | u8 | status | Select the antenna |
| `FF` | | 18 bytes (module 3) | Reception status, with no status before it |
| `F4`, `F6`, `F7`, `F9`, `FB`, `FE` | | status | Unknown |
| `F3`, `F5`, `FA` | | status, data | Unknown |

An application sends `09`, `03` and `01`, in that order.

The reply to a scan has bit (channel - 1) of a 64-bit number set for each channel: the low 32 bits,
then the high 32 bits, **each big-endian**.

In the reception status, byte 3 is 9 when there's a signal. Bytes 8–10 and 11–12 are error counts,
13–14 the raw signal quality (big-endian, `03E0` is a good one).

### Streaming

As for the T-DMB tuner, starting and stopping is `SET_INTERFACE`. Every packet is **192 bytes**, or
the driver ignores it: a 188-byte TS packet and 4 bytes of zeros, encrypted with AES-128 in CBC mode.

- The initialization vector is the session key, and the chain runs on from packet to packet until
  the next command `09`. So losing one packet breaks the next one as well, but no more.
- The session key is itself encrypted with AES-128, with the numbered key of a table of 64, which
  the tuner has built in. The PSP's copy is in `oneseg_core.prx`.

## Camera

The driver has one interface with two alternate settings:

| Alternate setting | Endpoint | |
|---|---|---|
| 0 | Bulk OUT | Stills |
| 1 | Isochronous OUT, `0x380` bytes, every interval | Video |

The microphone has interfaces of its own, with USB audio class descriptors, see
[below](#the-cameras-microphone).

### Commands

The first two bytes of a command are `02 00` or `03 00`. Only those that read something have a
reply: a vendor request, `bmRequestType` `41`, **bRequest 9, wValue the command**, to the driver's
interface, with up to 60 bytes.

| Command | Payload | Reply | |
|---|---|---|---|
| `01` | `0x20` bytes, see below | none | Start video |
| `02` | | none | Stop video |
| `03` | `0x14` bytes, see below | none | Take a still |
| `04` | | none | Stop stills |
| `05`, `06` | u8; u8, u16, u16 | none | Zoom in tenths (`0A` 1.0x to `1C` 2.8x), and an unknown setting |
| `09` | | u16 | Camera firmware version |
| `2B` | | u32 | State. Byte 2 is the lens's direction. Sent after the handshake and between other commands |
| `40`, `43` | u8; u16 | data | Read a register |
| `41`, `44` | u8, u8; u16, u8 | none | Write a register |
| `A0`–`A8`, `AA`–`AD` | | none | Picture settings |
| `AF` | u8 | none | Exposure, see below |

Without being asked, the camera can send bRequest `0A`, wValue `0x0010` and a u16, when the lens is
turned.

The exposure values, seen on a real PSP:

| Value | Exposure | | Value | Exposure |
|---|---|---|---|---|
| `04` | +1.5 | | `0B` | -0.3 |
| `05` | +1.3 | | `0C` | -0.5 |
| `06` | +1.0 | | `0D` | -0.7 |
| `07` | +0.7 | | `0E` | -1.0 |
| `08` | +0.5 | | `0F` | -1.3 |
| `09` | +0.3 | | `10` | -1.5 |
| `0A` | 0 | | | |

What follows is for camera versions **below `0x500`**. From there on, stills arrive as video does,
and the frame's size in a packet of its own (16 bytes, starting with `FF FE`).

### Video

| Offset in the payload | |
|---|---|
| 0 | Sensor resolution |
| 1 | Picture resolution |
| 2 | Frame rate: 3.75, 5, 7.5, 10, 15, 20, 30 or 60 per second, from 0 |
| 5 | White balance: 0 auto, 1 daylight, 2 fluorescent, 3 incandescent. Seen on a real PSP, which starts the video again when it's changed |
| `1A` | The biggest JPEG the application takes (u32) |

| Resolution | | | Resolution | |
|---|---|---|---|---|
| 0 | 1280x1024 | | 5 | 176x144 |
| 1 | 1024x768 | | 6 | 160x120 |
| 2 | 640x480 | | 7 | 480x272 |
| 3 | 352x288 | | 8 | 360x272 |
| 4 | 320x240 | | 9 | 1280x960 |

The host selects alternate setting 1, sends frames until command `02`, and selects alternate setting
0. A frame is a JPEG, in packets of exactly `0x380` bytes with a shorter one at the end. The first
thing in it has to be a comment with the frame's size:

```
FF D8               start of the JPEG
FF FE 00 0A         comment, 10 bytes
xx xx xx xx         the size of everything, little-endian
00 00 00 00
...                 the rest of the JPEG
```

The driver drops the frame if the size isn't right. An empty packet counts as a short one, so don't
send any within a frame. The driver only has two buffers of one packet each.

The frame's size also has to be a multiple of 4. Otherwise a real PSP gets wrong data in what comes
after the frame's last whole 64 byte block. That hardly shows on the screen, but movies are recorded
with it. Add a second comment to fill it up (the application leaves comments out of movies).

### Stills

The payload has the biggest JPEG the application takes (u32) at offset 0 and the picture resolution
at offset 7. The host selects alternate setting 0 again, which makes the driver forget the last
picture. Then it sends on the bulk endpoint:

1. A packet of exactly 6 bytes: the size of the JPEG (u32) and two zeros.
2. The JPEG, in packets of up to 64 bytes.

### The camera's microphone

This is a second driver in `usbcam.prx`. Its commands have the microphone's accessory bit, `01 00`, and
their own numbers:

| Command | Payload | Reply | |
|---|---|---|---|
| `01` | 14 bytes. `0C`: sample rate in kHz (u16: 11, 22, 44 or 48) | none | Start |
| `02` | | none | Stop |
| `03` | As `01`, then `01` | none | Start, with compressed sound. Its format isn't known |

Like a tuner, the host answers by selecting an alternate setting of the microphone's streaming
interface: 1 to start, 0 to stop. It then sends 16-bit mono samples (little-endian) on the isochronous
OUT endpoint, up to `0x80` bytes every millisecond. **`sceUsbCamReadMicBlocking` waits for them
forever.** Until it has seen alternate setting 0 after a stop command, the driver refuses to start
the microphone again.

## Microphone

The microphone on its own has a driver of its own, `usbmic.prx` (`USBMicDriver`), with the same
commands as the camera's microphone above. Skype starts it with `USBAccBaseDriver` and calls `sceUsbActivate(0x25B)`.

- It registers the accessory bit `0x0001`, so the handshake needs only that.
- When it's attached, it compares the accessory info with `4C 05 5B 02 01 10 01 00` and does nothing
  until they match. So the host has to send `SET_CONFIGURATION` again after the handshake, as for the
  GPS receiver.
- The PSP has no vendor interface besides the accessory one: interface 0 is USB audio control (a USB
  streaming input terminal to a speaker, "USB Accessory Mic"), interface 1 is audio streaming with
  alternate setting 1: an isochronous OUT endpoint of `0x80` bytes every millisecond, 16-bit mono PCM.
- The driver also has a list of 18 game IDs, whose use isn't known: `UCKS45012`, `UCKS45044`,
  `UCJS10009`, `UCJS10033`, `UCJS10034`, `UCJS10035`, `UCJS10050`, `UCJS10051`, `UCJS10053`,
  `UCJS10054`, `UCJS10066`, `UCES00254`, `UCAS40045`, `UCAS40077`, `UCAS40078`, `NPUG80155`,
  `NPUG80161` and `NPUG80162`.

## GPS receiver

This is a SiRF GPS chip behind a USB serial port. The messages are SiRF's binary protocol, which is
documented elsewhere: `A0 A2`, length, payload, checksum, `B0 B3`.

| Command | Payload | |
|---|---|---|
| `01` | | Start: the driver starts reading |
| `02` | | Stop |
| `03` | u8, then up to 59 bytes | Data for the chip. The first byte is 1 if it's a full command with more to follow |
| `04` | 8 bytes | Set the baud rate. Byte 0: 6 for 4800, 7 for 9600, `A` for 38400, `B` for 57600, `C` for 115200. Byte 7: `40` |

None has a reply. If byte 3 of the accessory info is **`0x16` or more**, the PSP expects a packet on
the second bulk endpoint after each command. Below that, it just waits a little.

The chip's data goes to the first bulk endpoint, in packets of up to 64 bytes.

After the handshake, if byte 5 of the accessory info is `0x10`, the PSP sends commands `04` and `01`.
Then it sets the chip up, and waits up to 10 seconds for the answer to each message. An
acknowledgment (message `0B` with the message's ID) is enough for all of them:

| Message | |
|---|---|
| `80` | Initialize |
| `95` | Satellite orbits from last time, if it has any |
| `A6` | Turn off messages `09`, `07`, `1B` and `0D` |
| `93` | Read the orbits. The chip may send any number of `0F` messages before the acknowledgment |
| `97`, `A7` | Power saving |
| `8F` | Static navigation on or off |

From then on it reads messages `02`, `04`, `29` (41, the one with the position) and `12`. It gives
up if there's nothing for 3 seconds.

## Adding an accessory

1. Find its product ID: start its application on the PSP, and look at `lsusb`.
2. Write an `Accessory` class: `Bit()` from the table above, `OnCommand()` for the commands and
   replies, `Tick()` for the data. `src/DmbAccessory.cpp` is the example.
3. List it in `src/Accessory.cpp`, and its product ID in `70-psp-usb-accessory.rules`.
4. `Link` has what accessories can do: replies, isochronous OUT and bulk OUT.
