# verpixeld receiver

Turns a Raspberry Pi with a HUB75 wall, an HDMI screen or both into a display for a
[verpixeld](https://github.com/Jan1503/verpixeld) host that runs somewhere else. The host does the layouts and video
and sends finished pictures over the network. The Pi shows them, plays the sound on its sound card, hands the host
the picture of a USB camera and the buttons of game controllers: one small program, about 12 MB of memory, no .NET.

```mermaid
flowchart LR
    H["verpixeld host<br/>NAS, PC or another Pi"] -- "picture, UDP 7777" --> R["verpixeld receiver<br/>Raspberry Pi"]
    H -- "sound, UDP 7779" --> R
    R -- "USB camera, MJPEG" --> H
    R -- "game controllers" --> H
    R --> W["HUB75 wall"]
    R --> D["HDMI screen or<br/>LED sending card"]
    R --> S["USB sound card"]
    P["controllers<br/>USB or Bluetooth"] --> R
```

- **Picture**: any size the LED library can drive, 30 pictures/s on 384 × 192, and the LED refresh hardly notices the network traffic
- **Sound**: the wall's videos, radio and games play on the sound card of the Pi
- **Camera**: a USB camera for a canvas in the Studio, off until you allow it
- **Game controllers**: pads at the Pi, by cable or Bluetooth, play the games on the wall; two pads, two players
- **HDMI**: the same picture on a TV, or on the sending card of a large LED wall, with or without HUB75 panels
- **Set up in the browser**: panel layout, colour order, test pictures, brightness

It behaves like the RP2350 network panels: it is found by the panel scan, has a small settings page, and knows
nothing about what it shows.

## Measured

Pi 4, 384 × 192 pixels (3 × 3 panels of 128 × 64), wired network:

| | |
|---|---|
| Pictures per second | 30 as sent by verpixeld, up to 50 |
| Lost pictures | none in about 2,700 |
| CPU besides the LED refresh | 25 % of one core at 30 pictures/s |
| Sound | no dropouts in 60 s, about 65 ms behind the host, 1.5 Mbit/s |
| Camera | 1 Mbit/s at 640 × 480, 9 Mbit/s at 1280 × 720 and 30 pictures/s |
| LED refresh with sound, camera, controllers or HDMI | within 2 % of the refresh without them |
| Data | about 53 Mbit/s when everything moves, next to nothing for a still picture |

Use a network cable. Wi-Fi has not been tested.

## Install

The panels are driven by the official [rpi-rgb-led-matrix](https://github.com/hzeller/rpi-rgb-led-matrix) library.
Its README covers the wiring, the sound module that has to be switched off, and `isolcpus=3`.

```bash
sudo apt install git g++ make libasound2-dev bluez
git clone https://github.com/hzeller/rpi-rgb-led-matrix
make -C rpi-rgb-led-matrix/lib
cd verpixeld-receiver
make
sudo make install
sudo systemctl enable --now verpixeld-receiver
```

`RGB_LIB=<folder>` points `make` at a library in another place.

If verpixeld itself is installed on the same Pi (service `rgbdisplay`), starting one stops the other, since both
use the same pins and ports.

## Set up

1. Open `http://<address of the Pi>:5000/` and enter the panels: rows, columns, chain, parallel, panel type.
   "Save and restart" takes two seconds. **Grid** and **Gradient** show whether it is right.
   If the matrix does not start with a setting, the page stays available.
2. In verpixeld, open Settings → Output → Network and scan for panels, or type in the address of the Pi. Size and
   format are taken from the receiver. It can be combined with other panels on one wall.

Contrast, brightness and white balance from verpixeld apply. The brightness curve does not: the LED library has its
own and applies it at full colour depth.

Without a signal the wall shows its name and address for ten minutes and then turns black. "Without a signal" can
also be `black` or `hold` (the last picture stays).

## Sound and camera

**Sound** goes to the first sound card that is not an HDMI socket. Another one can be set as an ALSA device
(`plughw:CARD=Go,DEV=0`), `off` switches it off. A wall added in verpixeld under Settings → Walls uses it right away;
otherwise choose the receiver as audio output there. The Pi's own headphone socket does not work, because the LED
library needs its hardware.

**Camera:** a USB camera that delivers MJPEG, such as most webcams. It is off until "USB camera for the host" is
switched on here. It then shows up in verpixeld as a camera of this wall, for a canvas in the Studio or on the
Create tab. The picture is passed on as the camera makes it, and only while it is used. Only the computer that
currently drives the wall gets it. It is not encrypted on the way.

The page has no password. Keep the Pi in your home network.

## Game controllers

Gamepads at the Pi play the games on the wall: Xbox and PlayStation pads, 8BitDo, GameSir and most others that
Linux knows as a gamepad. By cable they work right away. For Bluetooth, put the controller into pairing mode, press
**Search** in "Bluetooth controllers" on this page, then **Pair**. A paired controller connects again by itself
when it is switched on. `sudo make install` adds a D-Bus rule that lets the receiver (user `daemon`) talk to BlueZ.

The receiver sends the buttons to the host that drives the wall. verpixeld presses the keys of the game there, as
the Studio does for a gamepad in the browser: A is Space, Start is Enter, the d-pad and the left stick are the arrow
keys, unless the game binds `PadA`, `PadStart`, ... itself. The first controller that presses a button is player 1,
the next one player 2. A game with two-player controls binds `Pad2A`, `Pad2Left`, ...; a game without them takes
both controllers as player 1. "Game controllers" in the settings switches this off.

## HDMI

"HDMI output" shows the picture on the Pi's HDMI port as well: `fit` scales it in whole multiples to the screen,
centred and with sharp pixels (384 × 192 becomes 1920 × 960 on a 1080p screen); `pixel` puts one LED on one screen
pixel at the top left, as the sending cards of LED walls (Colorlight, Novastar) expect it. The display hardware does
the scaling, so it costs no CPU worth mentioning. "HDMI mode" is `auto` (what the screen prefers) or a size such as
`1920x1080`; `1920x1080` and `1280x720` also work with a sending card that does not tell its modes. With
"HUB75 panels" off the Pi drives only the screen; the size is then panel columns × chain by panel rows × parallel.

## Protocol

UDP port 7777, one datagram per fragment, big endian:

| Offset | | |
|---|---|---|
| 0 | `VPXR` | |
| 4 | u16 | frame number |
| 6 | u16 | fragment index; its data belongs at index × 1440 |
| 8 | u16 | number of fragments sent for this frame |
| 10 | u16, u16 | width, height |
| 14 | u8 | bit 0: key frame (every fragment is there) |
| 15 | u8 | 0 |
| 16 | | up to 1440 bytes of RGB, row by row |

Only fragments that changed are sent; everything is sent at least once a second. The receiver answers from the same
port with `VPXD`, `0x04` and the frame number when the picture is on the wall, and with `VPXD`, `0x03` when
something was lost and it needs a key frame. The host waits for the first answer before it sends the next picture.

One sender at a time: a second one is ignored until the first has been silent for two seconds.

Port 7778 answers the panel scan, with 24 as colour depth. The sender is `RgbStreamer` in
[PixPlane](https://github.com/Jan1503/pixplane).

Port 7779 takes the sound as [PixTone](https://github.com/Jan1503/pixtone) packets (48 kHz stereo, 7.5 ms each) and
`VVOL` for the volume. `/status` describes it in its `audio` part. `GET /camera?w=640&h=480&fps=15` on port 5000
answers with an MJPEG stream.

Game controllers go to the host from port 7777, to where the frames come from: `VPXD`, `0x05`, a sequence number
(u16), the controller (u8) and its buttons (u16, bit 0 A, then B, X, Y, LB, RB, LT, RT, Back, Start, Up, Down,
Left, Right). A packet goes out on every change and again every 100 ms while a button is held; the host lets go of
the buttons of a controller that has been silent for 1.5 s.

## Tests

`make test` checks the frame assembly, the sound queue, the settings, the controller buttons and where the
picture goes on an HDMI screen. It needs neither a Pi nor the library.

## License

GPL-3.0-or-later. The LED library is GPL-2.0-or-later.
