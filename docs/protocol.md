# Serial protocol between control board and display

Observed on a Chaffoteaux Talia Green. This is reverse engineered, not an official specification.

- **Confirmed**: seen on a real, running boiler.
- **Bench**: seen on a test bench (control board and display without sensors).

## Link

9600 baud, 8N1, one line in each direction. About 6 frames per second on the bench and about 8 on the
installed boiler.

## Frame

```
02 | L | type | payload ... | 03 | chk_lo chk_hi
```

| Field | Meaning |
|---|---|
| `02` | start |
| `L` | length byte; total frame size is `L + 5` |
| `type` | `50` from the control board, `51` from the display |
| `03` | end |
| `chk` | 16-bit sum of the bytes from `L` through `03`, low byte first |

A 12-byte hello frame (`02 07 50 20 01 01 01 00 00 03 7D 00`) is sent once at power-up (bench).

## Status frame: control board to display (25 bytes, `L = 14`)

Indexes start at 0.

| Byte | Meaning | Level |
|---|---|---|
| 3 | address, `3F` on the installed boiler, `3B` on the bench | Confirmed |
| 4 | temperature marker: `63` (`c`) boiler temperature; `43` (`C`) boiler temperature while heating, or heating setpoint for about 5 s after a dial click; `64` (`d`) hot water setpoint after a dial click; `20` blank | Confirmed |
| 5-7 | three ASCII characters of the digit display, for example `" 40"`, `Err`, `110`; `01 01 01` is blank | Confirmed |
| 8 | screen selector; `00` normal operation | Confirmed / bench |
| 9 | state code when byte 8 is `00`, otherwise message number | see below |
| 10 | `02` blinks the power LED; `50` and `5F` seen | Bench |
| 11 | bits `C0` mean error active on the bench; constant `C0` on the installed boiler, so not usable there | Bench |
| 12 | bit `04` power LED | Bench |
| 13 | display icons; bit `80` info screen | Bench |
| 14 | mode: `C6` winter, `C2` summer, `80` antifreeze, `00` off. Bit `20` is an extra flag, ignored | Confirmed |
| 15 | icons: bit `01` flame, bit `02` crossed-out flame | `01` confirmed |
| 16 | icons: `08` pressure screen, `10` "c", `20` house, `40` water drop | Bench |
| 17 | display language: bit `04` switched it to Italian and the change stayed. **Do not write to it** | Bench |
| 18 | level bars: high digit heating, low digit hot water (for example `21` = 2 heating bars, 1 hot water bar) | Confirmed |
| 19 | rotating data channel: `01`, `02`, `03`, `04`, `08` | Confirmed |
| 20-21 | value of the current channel | see below |
| 22 | `03` | Confirmed |
| 23-24 | checksum | Confirmed |

### Data channels

| Channel (byte 19) | Value |
|---|---|
| `01` | byte 20: flame bars (1 idle, 2 to 3 seen with the flame lit) |
| `02` | byte 20: `1E` or `20` seen, meaning unknown |
| `08` | byte 21: hot water setpoint in °C |

### State codes (byte 8 = `00`)

| Byte 9 | State |
|---|---|
| `01` | heating demand, "chauffage" (confirmed) |
| `02` | idle; in winter mode the display shows "Post Circ Chge" (observed by eye) |
| `04` | hot water, "sanitaire" (observed by eye, not captured) |
| `12` | off |
| `13`, `14`, `1E` | start-up |

Error message numbers are listed in [display_messages.md](display_messages.md).

## Key frame: display to control board (20 bytes, `L = 0F`)

| Byte | Meaning |
|---|---|
| 4 | hot water dial: signed steps since the previous frame (`01` = +1, `FF` = -1) |
| 5 | heating dial, same encoding |
| 6 | `01` ON/OFF, `02` reset, `10` menu/OK, `20` escape |
| 7 | `02` info, `04` mode |

The other payload bytes are constants or counters. On the installed boiler **one dial click is
1 °C** on both dials. A press of about 0.25 s on ON/OFF toggles the boiler.

Idle example from the bench:

```
02 0F 51 3B 00 00 00 00 00 00 00 00 87 00 00 00 00 03 25 01
```

## How key injection works

The bridge never adds frames. While a key press is pending it takes the next real display frame, sets
the key bits, recalculates the checksum and forwards it. The control board therefore sees one talker
at the normal frame rate. Sending extra frames alongside a connected display made the board restart
during early tests.
