# Coffee Panel

Touch panel for Philips coffee machines running ESPHome.

[![build](https://github.com/laurentiugrama/philips-coffee-panel/actions/workflows/build.yml/badge.svg)](https://github.com/laurentiugrama/philips-coffee-panel/actions/workflows/build.yml)

Pick a drink on a 3.5 inch touch screen, watch it brew, and keep an eye on drink statistics and maintenance. The
panel works with Home Assistant. A Direct mode without Home Assistant, talking to the machine itself, is
**experimental**.

<p align="center"><img src="docs/images/panel-home.png" width="480" alt="Home screen: drink tiles, today and month counts, next maintenance"></p>

## From setup to your first coffee

The screenshots below are taken from the panel itself (480 x 320) and from a phone or a computer. The panel ones
were made in demo mode, so the numbers are sample data.

### 1. Set it up from your phone

On first start the panel shows how to connect. Scan the code to join the panel's own Wi-Fi network; the setup page
opens by itself. Pick your home Wi-Fi, choose Home Assistant (or Direct), and save. The panel restarts and joins
your network.

| On the panel | On your phone |
|---|---|
| <img src="docs/images/panel-setup.png" width="420" alt="Setup screen with a QR code to join the panel's Wi-Fi"> | <img src="docs/images/web-setup-portal.png" width="260" alt="Setup page on a phone: pick the Wi-Fi network"> |

### 2. Pick a drink

Home shows a tile for each drink your machine makes. Tap one, and the panel asks before it sends anything to the
machine. A machine without milk drinks gets bigger tiles for the drinks it has.

| Home | Confirmation |
|---|---|
| <img src="docs/images/panel-home.png" width="420" alt="Home screen with four drink tiles"> | <img src="docs/images/panel-confirm.png" width="420" alt="Confirmation: is the cup in place?"> |
| **Machine with two drinks** | |
| <img src="docs/images/panel-home-two-drinks.png" width="420" alt="Home screen with two large drink tiles"> | |

### 3. Watch it brew

The brewing screen follows the drink, also when it was started with the machine's own buttons. Stop asks for
confirmation too.

<img src="docs/images/panel-brewing.png" width="420" alt="Brewing screen with progress ring, timer and Stop">

### 4. Statistics and maintenance

Swipe left on Home, or tap the service card: drinks per day, month or year, and when the brew group needs grease,
the AquaClean filter a change, or the machine a descale.

<img src="docs/images/panel-stats.png" width="420" alt="Consumption chart and maintenance reminders">

### 5. Settings: on the panel or in a browser

Long-press the status text ("Ready") for brightness, screen sleep, the machine controls switch, demo mode and a
code that opens the web settings. In the browser you change the connection, map the machine's entities, choose the Home tiles and
set the maintenance intervals. Secrets are never shown back. (The panel in the screenshot was built with
`CONTROLS=0`, so its machine controls are locked off; a default build has them on.)

| On the panel | In a browser |
|---|---|
| <img src="docs/images/panel-settings.png" width="420" alt="Settings on the panel"> | <img src="docs/images/web-settings.png" width="420" alt="Web settings page: status, connection, machine entities"> |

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
  needs a small hardware modification inside the machine, described by that project.
- An EP2333 / EP2339 (Series 2300, LatteGo) runs the `ep2333` branch of
  [the author's fork](https://github.com/laurentiugrama/ESPHome-Philips-Smart-Coffee/tree/ep2333) of that component, which adds the Series 2300 command set (`model: EP_2333`). Start
  from its [EP2333 template](https://github.com/laurentiugrama/ESPHome-Philips-Smart-Coffee/blob/ep2333/templates/Philips_EP2333.yaml).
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
