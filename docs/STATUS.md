# Status and known issues

Measured on the JC3248W535 with Home Assistant connected and the web settings server on (release candidate,
2026-12-29). Frame rates are what reaches the glass: average / minimum fps.

| Action | fps |
|---|---|
| Home to Statistics (slide) | 35 / 22 |
| Statistics to Home (slide) | 37 / 37 |
| Home to Brew (cross-fade) | 28-30 / 23-27 |
| Brew to Home | 28-30 / 26-27 |
| Settings open (after the first time) | 31 / 21 |
| Settings close | 28 / 19-21 |

Free internal RAM: 40 KB (largest block 26 KB) in Home Assistant mode, 55 KB in Direct mode, both with the web
server on. The floor is 24 KB free and an 8 KB block; below it the web server runs only on demand.

## Known issues

- Closing a confirmation dialog can show a gap of 0.5 to 0.7 s.
- The Brew screen's opening animation can drop to 19 fps; the status dot pulse can drop to 12 fps.
- The slide to the Statistics screen dips to about 20 fps, because the display transfer chunks were halved to save
  memory.
- The first opening of the on-screen settings after a start shows one pause of about 0.7 s while the screen is
  built.
- Home Assistant mode: "Last drink" takes its time from the package's `input_datetime.coffee_panel_last_counted_at`.
  Until the blueprint has counted one drink, an HA restart still shows as the last drink time.
- Statistics: the total above a bar that reaches the top of the scale is cut off.
- The over-the-air update server could fail to start ("cannot start the update server") in older builds. Updates now
  go through the web settings server; the error was not seen in the release candidate tests.
- The USB console accepts lines of at most 95 characters, so long `cfg set` or `portal post` forms must be split.
- EP2333: This release is tested on the owner's EP2333 (status and commands, through Home Assistant). Other models are
  untested on hardware (see [models](models.md)).
- Direct mode is experimental: tested against a simulated ESPHome device, not yet against a real machine.
- Panel-local counts (Direct mode, or HA without the package): setting the clock back can move or empty history days.
- Panel-local counts: a restart while the machine shows a problem in the middle of a drink (e.g. "Water empty") can
  count that drink twice.
- Panel-local counts: a drink whose status goes straight to empty or unknown is not counted (the blueprint counts it).
- Home Assistant blueprint: an "Idle" flicker in the middle of a brew can count the drink twice.
- The lock-out after five wrong passwords is for everyone: a device on your network that keeps guessing keeps you
  out too.
- The screen can pause for a moment when the setup portal opens or closes after a Wi-Fi outage.
- The reopened setup portal needs the web password; a panel without one, or a forgotten one, needs a factory reset.
- Direct mode: after a reconnect asked from the diagnostics, the next connection can drop once more.
- On-screen settings: a dim or off time set on the web page to 0 or a value that is not whole minutes shows an odd
  text.
- At a brightness below 10 %, dimming makes the screen brighter (the dim level is a fixed 10 %).
- Taps during the 220 ms fade of the on-screen settings are ignored.
- "Open web settings" gives no message on screen when the server cannot start (low memory).
- The web settings QR code is shown while the server is off (on-demand mode); start the server first.
