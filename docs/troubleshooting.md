# Troubleshooting

For USB logs run `pio device monitor` (see [building](building.md)). Never post logs or screenshots that show
your network details.

## The panel does not join Wi-Fi

- Only 2.4 GHz networks work.
- Check the password. Re-enter it: long-press the status text, then factory reset, and run setup again (this
  erases settings and history).
- If `CoffeePanel-XXXX` does not appear after a flash, press **RST**.

## The setup page does not open

Stay connected to `CoffeePanel-XXXX` even if the phone warns that it has no internet, turn off mobile data, and
open `http://192.168.4.1`.

## The web settings address does not load

Some networks and Android versions do not resolve `.local` names. Use the panel's IP address from your router.

If the address answers nothing at all, the server may be off: when memory is short it runs only on demand. Start
it in the on-screen settings (long-press the status text, Web settings).

## A script gets "Refused: not sent by the settings page"

Every POST must carry `X-Coffee-Panel: 1` and an `Origin` or `Referer` of the panel's own address. See
[install](install.md#web-settings).

## Home Assistant

| Symptom | Check |
|---|---|
| Connection refused or offline | The URL includes the port and is reachable from the panel's network |
| Token refused | The token is complete, not revoked, and its user is active |
| No machine to pick | The machine is added through the ESPHome integration; pick the status sensor instead |
| Drinks missing | The entity exists and is enabled in HA; otherwise map it by hand. A `select_` button also needs Play/Pause |
| Counts stay at zero | Package loaded (entities `counter.coffee_panel_*` exist) and the blueprint automation is on |

## Direct mode: machine not found

- mDNS does not cross subnets or VLANs; enter the address by hand.
- The key must match `api: encryption: key` exactly.
- Too many API clients: restart the machine's ESPHome device.

## A tap on a drink does nothing

The panel refuses a drink and shows why: machine offline, cleaning, preparing, brewing, or a problem such as an
empty water tank. Also check that "controls enabled" is on.

## No serial port when flashing

Use a data cable. Hold **BOOT**, press and release **RST**, release **BOOT**.
