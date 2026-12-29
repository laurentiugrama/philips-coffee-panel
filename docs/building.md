# Building from source

## Toolchain

[PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/index.html). It downloads ESP-IDF and
the compiler on the first build. Third-party components are included in `firmware/components/`.

    git clone https://github.com/laurentiugrama/philips-coffee-panel.git
    cd philips-coffee-panel/firmware
    pio run                # build
    pio run -t upload      # flash over USB-C
    pio device monitor     # logs

If the upload fails with "Device not configured", close other programs that hold the serial port.

## Optional pre-seed: panel.conf

End users do not need this. To skip the setup portal during development, copy `firmware/panel.conf.example` to
`firmware/panel.conf` and fill it in. Its values fill only settings that are still empty. The file holds secrets:
it is git-ignored, and a binary built with it contains them. Never share such a binary.

## Host tests

    bash tools/test_host.sh

Needs a C compiler with AddressSanitizer and UBSan, and the cJSON sources. By default they come from the ESP-IDF
package that PlatformIO installs, so build once first, or set `CJSON_DIR`.

## Over-the-air update from the command line

Set `OTA_PASSWORD` (and `OTA_HOST` or `OTA_IP`) in `panel.conf`, flash once over USB, then:

    pio run -t ota

`tools/ota_upload.py` sends `X-Panel-Key` (the `OTA_PASSWORD` built into the panel) and `X-Coffee-Panel: 1`. Builds
without `OTA_PASSWORD` take updates only from the web settings page.

## USB console

The panel answers commands on its USB serial port (115200 baud), one per line, at most 95 characters. Each reply
ends with `ok <command>`. `tools/panel.py` sends commands and saves screenshots; opening the port restarts the board.

| Command | Does |
|---|---|
| `ver`, `diag`, `mem` | build, status as JSON, free memory (internal, largest block, PSRAM) |
| `cfg show` | the settings as JSON (secrets shown as "set") |
| `cfg set <form>` | changes settings, the same form fields as the web page |
| `cfg reset` | factory reset (settings, local counts), then the setup portal |
| `cfg conf` / `cfg wifi` | factory reset, then all values / only Wi-Fi from `panel.conf` |
| `portal`, `portal post <form>` | setup portal state and step; complete the setup |
| `web`, `web open [min]`, `web close` | the web settings server |
| `hub`, `hub reconnect` | Home Assistant link; a new connection and discovery |
| `direct`, `direct <host>[:port] [key\|-]`, `direct browse` | Direct mode state; switch to a device; mDNS list |
| `nav home\|stats\|brew`, `settings open\|close`, `setup show\|hide` | screens |
| `tap x y`, `hold x y [ms]`, `swipe ...` | touch input |
| `shot`, `fps <ms>`, `fx`, `sleep <s>` | screenshot, frame rate, effect timing, sleep test |

The console can change settings and simulate touches, which includes starting drinks. Do not leave the USB port
connected to a computer that others control.

## Private data check

    python3 tools/scrub_check.py

It fails on IP addresses (documentation range excepted), MAC addresses and personal paths. To also block your own
words, list them one per line in a file outside the repository and set `SCRUB_DENYLIST` to its path.

## Screen assets

See `tools/assets/README.md` to regenerate fonts, icons and effects.

## Releases

Pushing a `v*` tag makes CI build, create a GitHub release and publish the web installer to GitHub Pages. The
installer writes four separate parts, so an update without "Erase device" keeps settings and history. The
release holds:

- `coffee-panel-merged.bin`: full image for manual flashing at offset 0x0. It erases settings and history.
- `bootloader.bin`, `partitions.bin`, `ota_data_initial.bin`: the other parts.
- `firmware.bin`: the app alone, for upload in the web settings (Firmware update), or over the air to a self-built
  panel with `OTA_PASSWORD`.

Repository settings needed once: **Pages > Source: GitHub Actions**, and in **Environments > github-pages**,
allow deployments from tags matching `v*`.
