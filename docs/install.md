# Install and first setup

## Flash from the browser

1. Open the [web installer](https://laurentiugrama.github.io/philips-coffee-panel/) in desktop Chrome or Edge.
2. Connect the panel with a USB-C data cable.
3. Click **Install** and choose the serial port.
4. If no port appears, hold **BOOT**, press and release **RST**, release **BOOT**, and try again.

The installer offers **Erase device**, unchecked by default. On a board used for something else before, you may
tick it for a clean start.

## Update

Install again from the web installer and leave **Erase device** unchecked. Settings and history are kept.

You can also upload the release's `firmware.bin` in the web settings (**Firmware update**), signed in with the web
password. A build that cannot start goes back to the previous one. The command-line update (`pio run -t ota`) works
only with builds you made yourself with an `OTA_PASSWORD` (see [building](building.md)).

## Flash by hand

**Warning: the merged image erases the panel's settings and history.** Use it for a first install or a clean
start only.

    pip install "esptool<5"
    esptool.py --chip esp32s3 write_flash 0x0 coffee-panel-merged.bin

## First boot

A panel without settings opens its own open access point, `CoffeePanel-XXXX` (XXXX: the end of the board's MAC
address). The screen shows the name, a QR code and the progress of each step.

1. Connect your phone to that network. The setup page opens by itself. If it does not, open
   `http://192.168.4.1`.
2. **Wi-Fi:** choose your 2.4 GHz network and enter its password.
3. **Mode:** Home Assistant (URL and token) or Direct (the machine's host name or IP address, and its API
   key). See [Home Assistant mode](home-assistant.md) or [Direct mode](direct-mode.md).
4. **Web password:** at least 8 characters; protects the settings page.
5. **Save.** The panel restarts and joins your Wi-Fi.

The setup network has no password and the page is plain HTTP, so the values you enter are sent unencrypted. Run
the setup where nobody else is in Wi-Fi range, or accept that risk. The same holds for a reopened portal (below):
the current web password you enter there crosses the open setup network unencrypted, so change it in the web
settings afterwards if strangers may have been in range.

A configured panel that cannot join its Wi-Fi for 5 minutes opens `CoffeePanel-XXXX` again, so you can enter a new
network. It keeps trying the old one meanwhile, and closes the access point when it gets back on.

- This page changes only the Wi-Fi name and password. Every other setting, the token or key and the web password
  stay as they are.
- It asks for the current web password first. Wrong passwords count toward the same lock-out as the web
  settings.
- A panel without a web password, or an owner who forgot it, needs a factory reset (on-screen settings) to set
  it up again.

## Web settings

Open `http://coffee-panel-xxxx.local` (the on-screen settings show the exact address and a QR code) and sign in
with the web password (any user name). There you can change Wi-Fi, mode, Home Assistant or device details, entity
mapping, Home tiles, maintenance intervals, brightness, sleep times, time zone, host name, "controls enabled" and
the password, upload a firmware, and read the diagnostics.

- Entity mapping, tiles, brightness and sleep times apply at once. Wi-Fi, mode, Home Assistant, device and host
  name changes restart the panel.
- **Time zone** is a POSIX TZ string, for example `CET-1CEST,M3.5.0,M10.5.0/3` for Central Europe. The default is
  UTC.
- Secrets are write-only: the page shows "set", never the password, token or key. The page cannot operate the
  machine.
- Five wrong passwords within a minute lock the page for 30 seconds.
- The page is plain HTTP on your network.
- When memory is short, the server runs only on demand: start it in the on-screen settings (Web settings).

Scripts that change settings must send the header `X-Coffee-Panel: 1` and a same-host `Origin` or `Referer`, as
the page does; the panel refuses other POST requests. Endpoints: `GET`/`POST /api/settings`, `GET /api/discovery`,
`GET /api/info`, `POST /api/restart`, `POST /api/factory_reset` (form `confirm=reset`), `POST /ota`, `GET /status`,
`GET /log`. All of them need the web password. `GET /version` answers without it with the build only (the update
tool finds the panel with it); with the password it also gives the Wi-Fi signal and channel.

## On-screen settings

Long-press the **status text** for: brightness, sleep, web address and QR code, demo mode, controls on/off,
restart, and factory reset (with a confirmation).

## Factory reset

On the panel (on-screen settings) or in the web settings. It erases the settings and the drink counts, history and
maintenance dates kept on the panel, then opens the setup network. Counts kept in Home Assistant stay there.

## Demo mode

Long-press the **clock**, or use Demo mode in the on-screen settings. The panel then shows a simulated machine and
sends nothing to a real one. Long-press the clock again to leave; the panel restarts.

## Maintenance intervals

Defaults: grease the brew group every 60 days (30 with heavy use), change the AquaClean filter every 90 days or
600 cups. Check your machine's manual and adjust them in the web settings.
