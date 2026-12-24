# Home Assistant package

Two optional files in `homeassistant/`. Both assume the ESPHome device is called `mower`, so the entities are `sensor.mower_state`, `button.mower_start_mowing` and so on; with another name, replace `mower_` in the entity IDs.

To install, copy a file to `/config/packages/` and enable packages in `configuration.yaml`:

```yaml
homeassistant:
  packages: !include_dir_named packages
```

## mower-package.yaml

Needs `sensor.mower_total_minutes`, which is disabled by default: enable it on the device page.

| Part | What it does |
|---|---|
| `script.mower_notify` | Every notification goes through it. It creates a persistent notification; replace its action with `notify.mobile_app_<phone>` to get them on a phone |
| Mower: error | State `error` for 20 s: sends the error text and code |
| Mower: did not come back | `returning` for 30 min |
| Mower: command failed | `Command Result` contains `failed` |
| Mower: in the station but not charging | `docked` for 30 min below 80 % |
| Mower: finished mowing | From `returning` to `charging` or `docked` |
| Mower: not reachable | Unavailable for 6 h, April to October only |
| `sensor.mower_blade_hours`, `sensor.mower_hours_since_cleaning` | Operating hours since `script.mower_blades_replaced` / `script.mower_cleaned` were last run |
| Mower: service due | Daily at 18:00 once a counter passes its interval (`input_number.mower_blade_interval_hours`, 100 h; `input_number.mower_cleaning_interval_hours`, 25 h) |
| Mower: rotate the start point | With `input_boolean.mower_rotate_start_point` on: at 06:00 sets the multi-zone start points so that all departures of the day start at 0, 25, 50 or 75 % of the boundary wire, in turn. Uses the `set_zones` action, see [component.md](component.md) |

## mower-lawn-mower-mqtt.yaml

A native `lawn_mower` entity, for the mower card and the `lawn_mower.start_mowing`, `lawn_mower.dock`, `lawn_mower.pause` and `lawn_mower.stop` actions. Home Assistant has no template `lawn_mower` platform and ESPHome has no `lawn_mower` entity **[C]**, so the file defines an [MQTT lawn mower](https://www.home-assistant.io/integrations/lawn_mower.mqtt) and two automations that copy the state to it and press the mower's buttons for its commands. It needs the MQTT integration with a broker.

`trimming` shows as mowing, `charging` as docked, `locked` as error. The mower has no pause: `pause` stops it like `stop`.
