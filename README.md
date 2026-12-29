# Coffee Panel

Touch panel for Philips coffee machines running ESPHome.

[![build](https://github.com/laurentiugrama/philips-coffee-panel/actions/workflows/build.yml/badge.svg)](https://github.com/laurentiugrama/philips-coffee-panel/actions/workflows/build.yml)

Pick a drink on a 3.5 inch touch screen, watch it brew, and keep an eye on drink statistics and maintenance. The
panel works with Home Assistant. A Direct mode without Home Assistant, talking to the machine itself, is
**experimental**.

> This is an unofficial community project. It is not affiliated with, endorsed by, or supported by Philips.
> The panel starts real drinks on your machine. Use it at your own risk.

Screenshots: to be added.

## Features

- Drink tiles for what your machine offers: espresso, coffee, americano, cappuccino, latte macchiato, hot water,
  plus double espresso and double coffee when your device has 2x select buttons (optional; hidden otherwise).
- Every drink, power change and Stop asks for confirmation on the screen first.
- Brewing screen that also follows drinks started with the machine's own buttons.
- Statistics (today, month, history chart) and maintenance reminders (grease, AquaClean, descaling).
- Setup from your phone: no compiling, no configuration files.
- A "controls enabled" switch for a status-only display, and a demo mode that needs no machine.

## What you need

- A Guition **JC3248W535** board (ESP32-S3, 480 x 320). See [hardware](docs/hardware.md).
- A Philips EP2220, EP2235, EP3243 or EP3246 machine already running the
  [ESPHome Philips Smart Coffee](https://github.com/TillFleisch/ESPHome-Philips-Smart-Coffee) component. This
  needs a small hardware modification inside the machine, described by that project. The owner's EP2333 also runs
  the component, although the component's model list does not name it.
- 2.4 GHz Wi-Fi.
- Optional: Home Assistant.

See [supported models](docs/models.md) for the drinks per model and the ESPHome buttons to add. EP2333:
This release is tested on the owner's EP2333 (status and commands, through Home Assistant).

## Quick start

1. **Prepare the machine.** Install the ESPHome component and check that the machine's status and buttons work.
2. **Flash the panel** with the [web installer](https://laurentiugrama.github.io/philips-coffee-panel/).
3. **Join the Wi-Fi** `CoffeePanel-XXXX` shown on the panel (scan its QR code). A setup page opens; if not, browse
   to `http://192.168.4.1`.
4. **Choose the mode.** Enter your Wi-Fi, then [Home Assistant](docs/home-assistant.md) or
   [Direct](docs/direct-mode.md) (experimental), then a password for the web settings.
5. **Pick a drink.**

Later changes: open `http://coffee-panel-xxxx.local`, or long-press the status text on the panel. Long-press the
clock for demo mode.

The setup network is open and the setup and settings pages are plain HTTP: what you type there (Wi-Fi password,
token, key) crosses the air or your network unencrypted. Set the panel up at home, and use it on a network you trust.

## Home Assistant or Direct?

| | Home Assistant (recommended) | Direct (experimental) |
|---|---|---|
| Connection | Home Assistant WebSocket API | ESPHome native API on the machine |
| Counters and history | Stored in Home Assistant | Stored on the panel |
| You provide | URL and token of a non-admin user | The machine's API encryption key |

## Documentation

- [Hardware](docs/hardware.md)
- [Install and first setup](docs/install.md)
- [Home Assistant mode](docs/home-assistant.md)
- [Direct mode](docs/direct-mode.md) (experimental)
- [Supported models](docs/models.md)
- [Building from source](docs/building.md)
- [Troubleshooting](docs/troubleshooting.md)
- [Known issues](docs/STATUS.md)

## Contributing and license

See [CONTRIBUTING.md](CONTRIBUTING.md). The project code is under the [MIT license](LICENSE); bundled third-party
code and fonts keep their own licenses, listed in [THIRD_PARTY.md](THIRD_PARTY.md).
