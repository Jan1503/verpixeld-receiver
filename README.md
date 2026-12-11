# verpixeld receiver

Turns a Raspberry Pi with a HUB75 wall into a display for a [verpixeld](https://github.com/Jan1503/verpixeld) host
that runs somewhere else. The host does the layouts, video and sound and sends finished pictures over the network.
The Pi only shows them: one small program, about 8 MB of memory, no .NET.

It behaves like the RP2350 network panels: it is found by the panel scan, has a small settings page, and knows
nothing about what it shows.

## Measured

Pi 4, 384 × 192 pixels (3 × 3 panels of 128 × 64), wired network:

| | |
|---|---|
| Pictures per second | 30 as sent by verpixeld, up to 50 |
| Lost pictures | none in about 2,700 |
| CPU besides the LED refresh | 25 % of one core at 30 pictures/s |
| Data | about 53 Mbit/s when everything moves, next to nothing for a still picture |

Use a network cable. Wi-Fi has not been tested.

## Install

The panels are driven by the official [rpi-rgb-led-matrix](https://github.com/hzeller/rpi-rgb-led-matrix) library.
Its README covers the wiring, the sound module that has to be switched off, and `isolcpus=3`.

```bash
sudo apt install git g++ make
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

The page has no password. Keep the Pi in your home network.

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

## Tests

`make test` checks the frame assembly and the settings. It needs neither a Pi nor the library.

## License

GPL-3.0-or-later. The LED library is GPL-2.0-or-later.
