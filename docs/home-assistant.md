# Home Assistant mode

The panel connects to Home Assistant (HA) over its WebSocket API. HA holds the counters, the history and the
maintenance data.

## 1. Prerequisites

- The machine runs the
  [ESPHome Philips Smart Coffee](https://github.com/TillFleisch/ESPHome-Philips-Smart-Coffee) component (EP2333 /
  EP2339: the `ep2333` branch of [the author's fork](https://github.com/laurentiugrama/ESPHome-Philips-Smart-Coffee/tree/ep2333)).
- It is added to HA through the ESPHome integration.
- The component's `language:` is `en-US` (the default).
- It has the buttons listed in [supported models](models.md#how-drinks-are-detected).
- Its status sensor and drink buttons work from HA.

## 2. Install the package

Copy `homeassistant/coffee_panel.yaml` into the `packages/` folder of your HA configuration. If you do not use
packages yet, add this to `configuration.yaml`:

```yaml
homeassistant:
  packages: !include_dir_named packages
```

If `configuration.yaml` already has a `homeassistant:` key, add the `packages:` line under it. Check the
configuration, then restart HA.

The package creates these entities, where `<drink>` is one of `espresso`, `coffee`, `americano`, `cappuccino`,
`latte_macchiato`, `hot_water`:

| Entity | Purpose |
|---|---|
| `counter.coffee_panel_<drink>_total` | Lifetime count |
| `sensor.coffee_panel_<drink>_today` | Count today |
| `sensor.coffee_panel_<drink>_month` | Count this month |
| `sensor.coffee_panel_cups_total` | All cups |
| `input_datetime.coffee_panel_grease_last`, `..._aquaclean_last`, `..._descale_last` | Last maintenance |
| `input_number.coffee_panel_grease_cups`, `input_number.coffee_panel_aquaclean_cups` | Cups recorded for maintenance |
| `input_datetime.coffee_panel_last_counted_at`, `input_text.coffee_panel_last_counted` | The last counted drink (the blueprint writes them; the panel shows "last drink" from the time) |

Do not rename these entities: the panel reads them by these ids.

## 3. Add the counting automation

1. In HA open **Settings > Automations & scenes > Blueprints > Import blueprint** and paste
   `https://github.com/laurentiugrama/philips-coffee-panel/blob/main/homeassistant/blueprints/automation/coffee_panel_count_drinks.yaml`
   (or copy the file into `blueprints/automation/coffee_panel/` in your HA configuration and reload).
2. Create an automation from the blueprint.
3. Choose your machine's **status sensor** and save.

A drink is counted when the status leaves "Brewing ..." or "Making ..." after at least 10 seconds, for any other
known status (not "unavailable" or "unknown").

Without the package the panel counts drinks itself and keeps them on the panel only: a factory reset loses them.
The on-screen settings and the web settings then say so and ask you to install the package for shared history
(`/api/info` reports `"history": "panel"`, or `"home_assistant"` with the package).

## 4. Create the panel's user and token

1. **Settings > People > Users > Add user.** Name it for the panel. Leave **Administrator** off.
2. Sign in to HA as that user (a private browser window works).
3. Open the user's profile, then **Security > Long-lived access tokens > Create token**.
4. Copy the token. HA shows it only once.

To revoke access, delete the token or the user.

The token grants everything that user can do in HA. Keep it private.

## 5. Configure the panel

In the setup page or the web settings, choose **Home Assistant** and enter:

- **URL**, for example `http://homeassistant.local:8123`. `https://` also works (reverse proxy or Home
  Assistant Cloud), but the local address uses less memory on the panel.
- **Token** from step 4.
The panel finds the machine by itself: the `sensor.*_status` whose name prefix has the most of the component's
entities. The web settings list what it found under **Machine entities**.

If you renamed entities, map them by hand there: status sensor, one start button per drink, power, Play/Pause.
A changed mapping applies at once.

## Troubleshooting

See [troubleshooting](troubleshooting.md#home-assistant).
