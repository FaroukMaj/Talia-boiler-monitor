# MQTT reference

Plain MQTT on port 1883. `<ID>` stands for your topic prefix: the examples assume
`Topic_Rx = <ID>/Rx` and `Topic_Tx = <ID>/Tx` in `firmware/include/secrets.h`. Clients must use a client ID
different from the device's.

## State

Values are published only when they change and are **not retained**. Publish `SYNC` to `<ID>/Rx` after
connecting to receive them all.

| Topic | Values |
|---|---|
| `<ID>/Tx/Mode` | `winter`, `summer`, `antifreeze`, `off`, `boot` |
| `<ID>/Tx/Temp` | boiler temperature in °C, or `none` |
| `<ID>/Tx/heater/temp` | heating setpoint in °C, or `unknown` |
| `<ID>/Tx/sanitaire/temp` | hot water setpoint in °C, or `unknown` until received |
| `<ID>/Tx/Error` | error code such as `110`, or `none` |
| `<ID>/Tx/Message` | error text, or `none` |
| `<ID>/Tx/Flame` | `off`, `1` to `6`, or `on` if the bar count is unknown |
| `<ID>/Tx/Screen` | `state: chauffage`, `state: Post Circ Chge`, `state: sanitaire`, `state: 0xNN`, `info: ...`, `error: ...` or `none` |
| `<ID>/Tx/heater`, `<ID>/Tx/sanitaire` | the bars the display shows, `0` to `6`, or `unknown`. Their temperature steps differ from the presets below, so do not calculate bars from temperatures |
| `<ID>/Tx` | full status as JSON |
| `<ID>/Tx/Status` | readable summary, sent after `SYNC` |

The heating setpoint is `unknown` until the heating dial has been clicked once, because the boiler
only shows it for about 5 seconds after a click.

## Commands

| Topic | Payload | Action |
|---|---|---|
| `<ID>/Rx` | `SYNC` | publish all state again |
| `<ID>/Rx/Mode` | `winter`, `summer`, `antifreeze`, `off` | press MODE until the boiler reports that mode (up to 4 presses, 45 s); `off` and leaving `off` use ON/OFF |
| `<ID>/Rx/heater/temp` | `40` to `82` | click until the setpoint matches |
| `<ID>/Rx/sanitaire/temp` | `36` to `60` | same for hot water |
| `<ID>/Rx/heater`, `<ID>/Rx/sanitaire` (or their `/temp`) | `+1` to `+20`, `-1` to `-20` | that many clicks, without waiting for the display |
| `<ID>/Rx/heater` | `1` to `7` | preset: 40, 47, 54, 61, 68, 75, 82 °C |
| `<ID>/Rx/sanitaire` | `1` to `7` | preset: 36, 40, 44, 48, 52, 56, 60 °C |
| `<ID>/Rx` | `status`, `version`, `sysinfo` | status JSON, firmware version, IP and signal strength |
| `<ID>/Rx` | `mode`, `heating+`, `heating-`, `sanitary+`, `sanitary-` [count] | raw key presses |
| `<ID>/Rx` | `restart` | reboot |
| `<ID>/Rx` | `reset_connexion` | erase Wi-Fi settings and reboot |
| `<ID>/Rx` | `OTA` | open the update access point for 5 minutes |

If the heating setpoint is unknown, an absolute heating request first sends one click up to read it.

## Results

Mode and temperature requests answer on `<ID>/Tx/Mode/result`, `<ID>/Tx/heater/result` and
`<ID>/Tx/sanitaire/result`:

- `done: ...` the action succeeded (for `+1` / `-1` it means the clicks were sent)
- `already ...` nothing to do
- `refused: ...` not sent (boiler off or starting, or bad value)
- `failed: ...` timeout, or the boiler did not follow

Send one request per setting and wait for its result (up to 120 seconds).

## Debugging

Publish `debug on` to `<ID>/Rx/debug` to mirror the frame trace to `<ID>/Tx/debug`. It switches off
after 10 minutes. Other text sent to `Rx/debug` is run as a console command, **including commands that
inject data on the boiler lines**. Restrict who can publish there.
