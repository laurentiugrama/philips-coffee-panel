# Hardware

## Display board

Guition **JC3248W535** (with capacitive touch):

- ESP32-S3 module N16R8: 16 MB flash, 8 MB octal PSRAM.
- 3.5 inch IPS, 480 x 320 in landscape, AXS15231B controller over QSPI.
- Capacitive single-point touch on I2C.

Other boards are not supported. Board-specific code lives in `firmware/main/board/`, so ports are welcome.

| Function | GPIO | Notes |
|---|---|---|
| LCD CS | 45 | strapping pin, safe here |
| LCD QSPI CLK | 47 | |
| LCD QSPI D0 / D1 / D2 / D3 | 21 / 48 / 40 / 39 | |
| LCD reset, DC | none | no reset line; QSPI uses opcodes instead of DC |
| Backlight | 1 | PWM |
| Touch SDA / SCL | 4 / 8 | I2C address 0x3B |
| Touch INT / RST | not wired | polled |

## Power and orientation

- Power the panel through USB-C with a 5 V supply. A supply that can deliver 1 A is a safe choice.
- The first flash needs a USB-C **data** cable; many cables only charge.
- The USB-C connector sits on one of the board's short edges, so in landscape it ends up on the left or the right
  side of the screen. Release builds use one fixed rotation (90 degrees); check where the connector ends up before
  you design a mount or choose a cable. To turn the picture the other way, build from source with
  `CONFIG_PANEL_ROTATION_270` (menuconfig: Coffee panel > Landscape rotation).

## Case

The project ships no case design. Any enclosure made for the JC3248W535 should fit. Contributions are welcome.

## Coffee machine

The panel does not connect to the machine by wire. The machine needs its own ESPHome device running the
[Philips Smart Coffee component](https://github.com/TillFleisch/ESPHome-Philips-Smart-Coffee). Follow that
project for the parts and the wiring. Opening the machine affects its warranty. For an EP2333 / EP2339 (Series
2300), use the `ep2333` branch of [the author's fork](https://github.com/laurentiugrama/ESPHome-Philips-Smart-Coffee/tree/ep2333) and its
[EP2333 template](https://github.com/laurentiugrama/ESPHome-Philips-Smart-Coffee/blob/ep2333/templates/Philips_EP2333.yaml).
