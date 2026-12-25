# ESPHome component `snk_mower`

The custom component in [`components/snk_mower/`](../components/snk_mower/) replaces the original display-board firmware: it keeps the link to the mainboard (U13) alive, unlocks it with the PIN, drives the display, buzzer and buttons, reads the rain sensor and exposes the mower to Home Assistant. A complete configuration is [`esphome/snk-mower.yaml`](../esphome/snk-mower.yaml); installation is in [install.md](install.md).

It needs ESP-IDF (`framework: type: esp-idf`) and a UART at 230400 baud on GPIO17 (TX) / GPIO16 (RX).

```yaml
external_components:
  - source: github://neutrinus/lux-tools-rmr300@main:components
    components: [snk_mower]

uart:
  id: mower_uart
  tx_pin: GPIO17
  rx_pin: GPIO16
  baud_rate: 230400
  rx_buffer_size: 512

snk_mower:
  id: my_mower
  uart_id: mower_uart
  pin: !secret mower_pin
  buzzer_pin: 27
  rain_pin: 36
  mower_state:
    name: "State"
  battery_level:
    name: "Battery"
```

## Options

| Option | Default | |
|---|---|---|
| `pin` | none | The mower's 4-digit PIN, as a string. Without it the PIN is given at run time with `set_pin()` and kept in flash |
| `display_clk`, `display_mosi`, `display_cs` | 33, 25, 32 | Display shift-register pins |
| `display_off_timeout` | 0 (never) | Minutes of inactivity after which the display goes blank (not while mowing, returning, charging or in error) |
| `display_night_brightness` | 20 | Display brightness in night mode, % |
| `buzzer_pin` | — | 27 on the display board. Without it the buzzer is silent |
| `rain_pin` | — | 36 on the display board. Without it the rain sensor is off and "dry" is reported |
| `rain_drive_a`, `rain_drive_b` | 18, 5 | Rain electrode drive pins |
| `rain_threshold` | 4000 | ADC average (0–4095) at or above which the sensor reads dry. The original firmware uses 3000, but a wet sensor stays above that (3100–4000 in heavy rain, a steady 4095 dry); see the `rain_adc` sensor to tune it |
| `rain_dry_hold` | 15min | How long the sensor must read dry before `raining` clears. In rain it reads 4095 for up to ~10 min at a time |

## Entities

All entities are optional; add the ones you want with at least a `name`. Standard ESPHome entity options (`disabled_by_default`, `entity_category`, filters, …) apply.

| Key | Type | Content |
|---|---|---|
| `mower_state` | text | `idle`, `mowing`, `trimming`, `returning`, `charging`, `docked`, `error`, `locked`, `unknown` |
| `battery_level` | sensor, % | Battery charge |
| `error_code` | sensor | Mainboard error bitmask, 0 = no error |
| `raining` | binary | Rain sensor wet |
| `is_mowing`, `is_charging`, `is_docked`, `is_returning` | binary | Derived from the state (mowing includes edge trimming; docked includes charging) |
| `cut_area`, `work_area` | sensor, m² | Diagnostic |
| `total_minutes`, `on_minutes` | sensor, duration | Operating time counters; Home Assistant can show them in hours or days. Diagnostic |
| `rain_delay` | sensor, duration | Rain delay set on the mower. Diagnostic |
| `bat_health` | sensor, % | Diagnostic |
| `light_level` | sensor | Mainboard light level. Diagnostic |
| `rain_adc` | sensor | Raw rain-sensor average. Diagnostic |
| `error_text` | text | The error bitmask as text with the code of the manual, e.g. `No boundary signal (E11)`; `No error` at 0 |
| `rain_state`, `border_state`, `stop_state`, `bat_lv`, `bat_ctime`, `bat_dtime`, `bat_min_temp`, `current_area`, `cur_minutes` | sensor | Raw status-frame fields of the same name, published as U13 sends them; units not established **[I]**. Diagnostic |
| `zones` | text | Multi-zone start points as the mower reports them: `on: 0%/50, 50%/50, 0%/50, 50%/50` is position along the wire / share of departures for each of the four points. Diagnostic |
| `mb_log` | text | Last log line of the mainboard (`0x15000001`), cut to 255 characters. Diagnostic |
| `command_result` | text | Outcome of the last `start_mowing()`, `return_to_dock()`, `stop_mowing()` or `trim_edge()`: `start: ok` as soon as U13 reports the expected state, `start: failed (state N, error E)` if it has not within 15 s. Diagnostic |
| `device_name`, `model`, `serial`, `firmware_version`, `battery_name` | text | Mainboard device info. Diagnostic |

## Actions

Call them from lambdas (`id(my_mower).start_mowing();`):

| Method | Effect |
|---|---|
| `start_mowing()` | START, then OK: `0x10000007`, `0x10000001` |
| `return_to_dock()` | HOME, then OK: `0x10000007`, `0x10000002`. While mowing or edge trimming, a remote stop `0x10000023` is sent first and HOME follows once the mower has stopped |
| `stop_mowing()` | Remote stop `0x10000023` |
| `trim_edge()` | Edge trim `0x10000015` (only from the station) |
| `key_start()`, `key_home()`, `key_ok()` | Front buttons: START/HOME arm a 3 s window, OK confirms. Wire them to `gpio` binary sensors on GPIO22/21/19 (`INPUT_PULLUP`, inverted) |
| `set_display_night(bool)` | Night mode on/off |
| `set_zones(enable, pos1..4, share1..4)` | Writes the multi-zone start points with `0x30000018`, reads them back with `0x300000A8` and reports `zones: ok` or `zones: failed (…)` on `command_result`. `posN` is the position along the wire in % of its length, `shareN` the % of departures from that point **[I]**; the distance fields (`meter_*`) are sent back as last read. Not yet tried on a mower |
| `show_text(text, seconds)` | Shows up to 4 characters on the display for that time (digits, `-`, `_` and the letters the 7-segment font has); 0 s removes it |
| `set_pin(pin)` | Tells the component the PIN the mower already has, when the configuration has no `pin:`. Stored in flash; does not change the PIN on the mower |
| `change_pin(old, new)` | Changes the PIN on the mower with the frames of the original settings menu (`0x30000006`, `0x30000009`, `0x30000010`, `0x30000007`). Both are 4-digit strings. The outcome is published on `command_result` (`pin: ok`, `pin: failed (old PIN rejected)`, …). The new PIN is stored in flash and used instead of `pin:` until the configuration carries the new PIN |

## Firmware updates

After an OTA update only the ESP restarts. U13 keeps running and tolerates a missing link for ~20 min, but at the next power-on a firmware that cannot talk to U13 misses the handshake and U13 cuts the power after ~16 s, too short for another update. Two things guard against that:

- `link_verified()` is true once U13 has answered the device-info poll sent at link-up. The example YAML calls `safe_mode.mark_successful` then, and sets `boot_is_good_after: 15min` and `boot_is_good_on_shutdown: false` so that time alone does not confirm a firmware.
- A firmware still waiting for confirmation that gets no answer within 5 min marks itself invalid and reboots into the previous one.

Both need a bootloader built with rollback support (ESPHome's `enable_ota_rollback`, on by default). OTA does not replace the bootloader, so a board first flashed by an ESPHome without it needs one flash over the serial port. The boot log line `Bootloader rollback` tells which one is installed **[C]**. Without rollback support nothing changes: the firmware runs as before.

## Error codes

U13 reports errors as a bitmask. The display shows the code the manual lists for the lowest set bit, or `EE`; `error_text` names every set bit. Bit names follow the "old model" list of the [Sunseeker integration](https://github.com/Sdahl1234/Sunseeker-lawn-mower). 16 = `E11` was seen on the original display **[F]**; the other E-codes are matched to the manual by meaning **[I]**.

| Value | Meaning | Display |
|---|---|---|
| 1 | Rolled over | `E6` |
| 2 | Trapped / obstacle sensor | `E4` |
| 3 | Working area too large | `E14` |
| 4 | Lifted | `E5` |
| 8 | Docking failed | `E8` |
| 16 | No boundary signal | `E11` |
| 32 | Outside the working area | `E1` |
| 524288 | Wheel motor blocked | `E2` |
| 1048576 | Blade blocked | `E3` |
| 2097152 | Slope too steep | `E7` |
| 4194304 | Display board link lost (no frame for 3 s) | `EE` |
| other bits | Battery, charging, wire and sensor faults, see `snk_mower_settings.cpp` | `EE` |
| `send_raw_json(json)` | Sends any JSON object as a frame (debugging) |

## What it does

- **Link**: sends ESP_BOOT and polls at start, answers the mainboard's boot handshake, then sends a keepalive every 500 ms and the WiFi/BT status every second, like the original. A timer keeps the keepalive going while the main loop is blocked (e.g. during an OTA upload), so the mainboard never sees a gap of 3 s. Echoes of its own frames during mainboard boot are ignored.
- **PIN**: sent when the mainboard asks for it (`{"lock":1}`) and once at link up; up to five retries if rejected, then the state shows `locked`.
- **Display**: shows `boot`, then the state (`IdLE`, `Mow`, `Cut`, `HoME`, `ChAr`, `dock`, the manual's error code such as `E11`, `LoCK`), alternating with the battery percentage, and with `rAIn` while the rain sensor reads wet and the mower waits; `otA` during an update; `byE` on power-off. Multiplexed at 2 ms per digit from a hardware timer, like the original.
- **Buzzer**: short beeps on key presses, a beep when mowing starts, a long one on errors.
- **Rain**: same measurement as the original firmware, with a higher default threshold (4000 instead of 3000) and a dry hold time (see `rain_threshold`, `rain_dry_hold`); the state goes to the mainboard as `0x22000000` (1 dry, 2 raining), which starts the mainboard's own rain delay. The mainboard ignores it when its rain setting (`rain_en` in `0x330000A7`) is off; the component logs a warning then.
- **Logging**: at DEBUG every non-periodic frame is logged as `TX {...}` / `RX {...}`, and the first 80 frames after boot are printed again 60 s after boot (the API log connects too late to see them). Mainboard log lines (`0x15000001`) appear as `MB log: ...`. Link statistics every 10 s at VERBOSE.

The protocol itself is documented in [protocol.md](protocol.md).
