# Supported models

The panel works with machines that run the
[ESPHome Philips Smart Coffee](https://github.com/TillFleisch/ESPHome-Philips-Smart-Coffee) component. It shows
only the drinks your machine exposes. The EP2333 / EP2339 (Series 2300) needs the `ep2333` branch of
[the author's fork](https://github.com/laurentiugrama/ESPHome-Philips-Smart-Coffee/tree/ep2333), which adds that series' command set.

## Drinks per model

The component lists these models and sends these drink commands for each `model:` setting. The panel is
**untested on hardware** with all of them.

| Drink | EP2220 | EP2235 | EP3243 / EP3246 |
|---|---|---|---|
| `model:` setting | `EP_2220` (default) | `EP_2235` | `EP_3243`, `EP_3246` |
| Espresso | yes | yes | yes |
| Coffee | yes | yes | yes |
| Hot water | yes | yes | yes |
| Cappuccino | no | yes | yes |
| Americano | no | no | yes |
| Latte macchiato | no | no | yes |

The EP2220 also has a steam function, which the panel does not offer.

**EP2333:** This release is tested on the owner's EP2333 (status and commands, through Home Assistant). The
machine runs the `ep2333` branch of [the author's fork](https://github.com/laurentiugrama/ESPHome-Philips-Smart-Coffee/tree/ep2333) (`model: EP_2333`); start from its
[EP2333 template](https://github.com/laurentiugrama/ESPHome-Philips-Smart-Coffee/blob/ep2333/templates/Philips_EP2333.yaml).

The component lists no 1200, 4300 or 5400 series model.

Reports of working (or failing) models are very welcome: open an issue with the model number and the entity list
of your ESPHome device.

## Double drinks

The component has no button action for a double espresso or coffee. The panel shows 2x only if the machine has
an extra button of your own, `select_espresso_2x` or `select_coffee_2x`.

A button whose object id starts with `select_` (in Home Assistant also `<machine>_select_...`) only selects the
drink: the panel presses it, waits up to 15 seconds for the status "... selected", then presses Play/Pause. Such a
drink is offered only when Play/Pause exists. A button with any other name, mapped by hand, is pressed once and must
start the drink itself. The same rule applies in Home Assistant and Direct mode.

## How drinks are detected

The panel looks for the machine's entities by ESPHome object id, which ESPHome derives from the `name:` in your
YAML. A drink is offered when its start entity exists.

| Role | Default object id | Name that gives it | Component platform and action |
|---|---|---|---|
| Status text | `status` | Status | text sensor |
| Power switch | `power` | Power | switch |
| Play/Pause (also Stop) | `play_pause` or `select_play_pause` | Play/Pause or Select play/pause | button `PLAY_PAUSE` |
| Espresso | `make_espresso` | Make Espresso | button `MAKE_ESPRESSO` |
| Coffee | `make_coffee` | Make Coffee | button `MAKE_COFFEE` |
| Hot water | `make_hot_water` | Make Hot Water | button `MAKE_HOT_WATER` |
| Cappuccino | `make_cappuccino` | Make Cappuccino | button `MAKE_CAPPUCCINO` |
| Americano | `make_americano` | Make Americano | button `MAKE_AMERICANO` |
| Latte macchiato | `make_latte_macchiato` | Make Latte Macchiato | button `MAKE_LATTE` |

The component's example files do not define every `MAKE` button. Add the missing buttons and use the names above, or map your entities in the web
settings. Example:

```yaml
button:
  - platform: philips_coffee_machine
    controller_id: coffee_machine   # the id of your philips_coffee_machine
    action: MAKE_HOT_WATER
    name: "Make Hot Water"
```

Keep the component's `language:` at `en-US` (the default). The panel reads the English status texts.

The Home screen shows up to four drink tiles (by default the first four available). Choose and order them in
the web settings.
