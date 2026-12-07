# Display message table (status frame byte 9)

These are chronological bench notes: later sections correct earlier ones. For the current
understanding see [protocol.md](protocol.md).

Measured on the bench 2026-11-14 with the console command `dset 09 <value>`: what the DOTTED area of the display
shows for each value of byte 9 of the control board -> display status frame.
The spelling is what was typed while reading the display.

| Byte 9 (hex) | dec | Dotted area shows |
|---|---|---|
| `00` | 0 | overheat |
| `01` | 1 | pressure sens error |
| `02` | 2 | flow check failed |
| `03` | 3 | Flow Check failed |
| `04` | 4 | flow check failed |
| `05` | 5 | Flow Check failed |
| `06` | 6 | Flow Check failed |
| `07` | 7 | Filling Needed |
| `08` | 8 | push filling key |
| `09` | 9 | nothing changed |
| `0A` | 10 | same |
| `0B` | 11 | Return Probe damaged |
| `0C` | 12 | Outdoor sensor Damaged |
| `0D` | 13 | Floor stat open circuit |
| `0E` | 14 | primary probe test failed |
| `0F` | 15 | flow check failed |
| `10` | 16 | flow check failed |
| `11` | 17 | flow check failed |
| `12` | 18 | filling needed |
| `13` | 19 | Push filling key |
| `14` | 20 | filling not completed |
| `15` | 21 | filling not completed |
| `16` | 22 | too many filling attempts |
| `17` | 23 | too many filling attempts |
| `18` | 24 | same |
| `19` | 25 | storage lower probe damaged |
| `1A` | 26 | Tank probe damaged |
| `1B` | 27 | solar collector probe damaged |
| `1C` | 28 | DHW in probe open circuit |
| `1D` | 29 | solar coll max temp |
| `1E` | 30 | Solar Coll Frost Prot |
| `1F` | 31 | Tank overheat |
| `20` | 32 | Display EEPR err |
| `21` | 33 | PCB fault |
| `22` | 34 | Too many resets |
| `23` | 35 | PCB fault |
| `24` | 36 | PCB fault |
| `25` | 37 | PCB fault |
| `26` | 38 | Mdm-Bus Com err |
| `27` | 39 | GPRS mdm error |
| `28` | 40 | Sim card error |
| `29` | 41 | Mdm-PCB Com err |
| `2A` | 42 | Mdm in1 error |
| `2B` | 43 | Mdm In2 error |
| `2C` | 44 | room sensor open circuit |
| `2D` | 45 | no flame detected |
| `2E` | 46 | flame sensed with  gas valve closed |
| `2F` | 47 | flame lift |
| `30` | 48 | 1st Ignit Failed |
| `31` | 49 | 2nd Ignit Failed |
| `32` | 50 | Flame lift |
| `33` | 51 | Flame lift |
| `34` | 52 | Fumes overflow |
| `35` | 53 | Fumes overflow |
| `36` | 54 | Low fan speed |
| `37` | 55 | Flue sensor open circuit |
| `38` | 56 | APS or FAN off |
| `39` | 57 | APS or FAN off |
| `3A` | 58 | Flue overheat |
| `3B` | 59 | Exchanger probe open circuit |
| `3C` | 60 | Fan error |
| `3D` | 61 | APS late closing |
| `3E` | 62 | APS close-open |
| `3F` | 63 | Low fan speed |
| `40` | 64 | Flue overheat |
| `80` | 128 | TEXT ERROR 67 |
| `FF` | 255 | TEXT ERROR 67 |

Notes:
- `0A` (the value the board sends during the real error `110`) and `18` were logged as "same": the text that was already on the display.
  Confirm the exact wording of that text (expected: "Snd Sensor damaged") and add it here.
- `09` showed no change. `80` and `FF` give a generic `TEXT ERROR 67`: out of range, the table ends below `80`.
- Many numbers share one text (e.g. `02`..`06`, `0F`..`11`, `2F`/`32`/`33`): not a bug, the display list has duplicates.
- Not probed: `41`..`7F`. `40` gave `Flue overheat`.

## Other status-frame bytes (bench probe 2026-11-14)

Frame byte numbers in decimal here (hex: `0A`=10, `0B`=11, `0C`=12, `0D`=13).
Real values in the error state: byte 8 = `17`, 9 = `0A`, 10 = `00`, 11 = `C0`, 12 = `06`, 13 = `09`.
The dotted area shows "Snd Probe Damaged" with the real frame (byte 9 = `0A`).

| Byte | Result |
|---|---|
| 8 (`17`) | selects what the dotted area shows: `00` -> "EASY OFF. press reset to cancel"; low nibble set (`01`,`02`,`04`,`08`,`FF`) -> the byte-9 message ("Snd Probe Damaged"); only the high nibble (`10`,`20`,`40`,`80`) -> "Service Name" |
| 10 | `02` -> "Power LED Blinking literally" (the physical power LED blinks); `04`..`80` -> normal message. `00`, `FF`, `01` read "Service Name": probably carried over from the previous test, recheck |
| 11 | no visible change for any value (`00`, `FF`, each bit) |
| 12 (`06`) | **bit `0x04` = power LED on**: `04` and `FF` keep it on; `00`, `01`, `02`, `08`..`80` -> "POWER LED OFF literally" |
| 13 (`09` winter/summer, `00` antifreeze) | **icon / LCD segment bits**: `01` = "CO" of COMFORT, `08` = "MFORT" of COMFORT, `40` = "E" of COMFORT, `02` = phone icon, `04` = sanitary timer icon, `20` = heating timer icon, `80` = "i" icon, `10` = nothing visible (blink bit). `FF` lights all of them |

Not found yet: the flame bars. Not in bytes 8-13. Next to probe: 15, 16, 17 (`00 80 00` normally), 19, 20, 21, and byte 14's other bits.

## Bytes 15, 16, 17, 19-21 (bench probe 2026-11-14 04:44-04:52)

Decimal byte numbers here (hex: `0F`=15, `10`=16, `11`=17, `13`=19, `14`=20, `15`=21). Real values: 15 = `00`, 16 = `80`, 17 = `00`.

| Byte | Bit | What lit up on the display |
|---|---|---|
| 15 | `01` | **flame level 1** (flame icon with one bar) |
| 15 | `02` | the cross of the "no flame" icon |
| 15 | `04` | "a bizarre icon" (not named yet) |
| 15 | `08` | solar icon |
| 15 | `10` | boiler icon |
| 15 | `20` | "ext" next to the 7-segment digits |
| 15 | `40` | "int" next to the 7-segment digits |
| 15 | `80` | mains plug icon |
| 16 | `01` | mains plug icon (same icon as byte 15 `80`) |
| 16 | `02` | "auto" icon |
| 16 | `04` | reset icon |
| 16 | `08` | ".0 bar" pressure screen (the ".0" is on the 7-segment digits) |
| 16 | `10` | "c" next to the first 7-segment digit |
| 16 | `20` | home icon |
| 16 | `40` | water droplet icon |
| 16 | `80` | nothing visible (this is the normal value `80`) |
| 17 | `04` | **the dotted-area text changed to Italian, and STAYED Italian afterwards** |
| 17 | others | nothing changed (`00`, `FF`, `01`, `02` before the Italian change; the rest cannot be judged after it) |
| 19, 20, 21 | all | nothing changed |

Caution: the language change is a persistent setting change on the display, not a temporary patch. Do not sweep byte 17
again without a plan to restore it. All answers after test 25 were made with an Italian display.

Flame: byte 15 holds the flame icons (bit `01` = flame level 1, bit `02` = no-flame cross). The remaining flame
bars (levels 2-7) were not seen yet: probe byte 15 with values like `03`, `07`, `0F`, and check whether the other
bytes carry the bar count. Hypothesis only: a real boiler with a flame probably sets byte 15 bit `01`.

## Byte 18 sweep (2026-11-15)
Byte 18 = bars: high nibble = heating bars, low nibble = sanitary bars. 0 = no bars, 1..6 = that many bars, 7 shows the same as 6 (max 6). No flame bars here.

## Byte 15 combos (2026-11-15)
Bit 02 (no-flame cross) hides the flame: any value with bit 02 set shows 'no flame' even if bit 01 is set (03, 07, 0F, 13, 17...). Bit 01 alone (01, 05, 09, 11) = flame level 1. Bit 04 = the previously 'bizarre' icon, called 'wired icon' in the 07/0F/17/1F answers. Bits 08/10/20/40 add solar/boiler/ext/int independently. No extra flame bars in byte 15: levels 2-7 must be in another byte (3, 4 or elsewhere).

## Bytes 3 and 4 (2026-11-15)
Byte 3: every tested value (00-07, 10-70) turned the whole display off, so it is a fixed address/header byte of the frame. Leave it alone. Byte 4: looks like a 4th 7-segment character before the 3-char text: 30 = '0', 50 = 'P', 70 = 'p' shown before 'Err 110'; 20/40/60/01-07/10 = blank (display looked idle); 00 = error screen not shown, only repair icon. No flame bars. No persistent settings changed.

## Flame bars found (2026-11-15, byte 15 held at 01)
FRAME BYTE 20 (probe label 14) = flame bars: 01..06 = that many bars, 07 = 6 (max). Frame byte 19 (label 13): 01 = flame blinks, 02 = no bars + '.0' blinking lower left of the 7seg, 03..07 = flame with no bars. Frame byte 11 (label 0B) and 21 (label 15): no visible change. Note: probe --byte values are hex, so label 13/14/15 = frame bytes 19/20/21.

## No-error run in French (2026-11-15)
With bytes 5-7 = ' 50', flame level 3, display language French: byte 9 00-1E show French error texts (same index list as English, translated), 1F-3F show nothing (the French table ends at 1E; English goes to 40). Still only error messages; the operating texts (sanitaire / chauffage / post circulation) did not appear in byte 9 00-3F. The language was then set back to French.

## Real idle/pressure screen (2026-11-15)
Live control-board frame: 02 14 50 3B 01 01 01 01 18 75 00 C0 06 80 C0 00 88 00 00 [00|02] 00 00 03 chk. Display shows '.0 bar' + 'i' icon + dotted text 'pression circuit chauffage' (French). So byte 8 = 18 and byte 9 = 75 produce that screen; byte 16 = 88 (bit 08 .0 bar), byte 13 = 80 ('i'). Bytes 5-7 are 01 01 01 (7seg blank). Byte 19 alternates 00/02 each frame (blink phase).

## Error flag = byte 11 (2026-11-15)
Real error frames carry C0 in byte 11 (and 06 in byte 12). Byte 16 is NOT the repair icon (00/08/80/88 left the repair icon and Err code on screen). Setting byte 11 to 00, 40, 80, 02 or 04 turned the display to idle (no error), so bits 40 AND 80 of byte 11 together mean 'error active' (repair icon + error code). Byte 12: 04 = idle/LED on, 00/40/80 = power LED off, 02 = idle.

## Idle (byte 11 = 00), byte 8 sweep 00-1F, French (2026-11-15)
With the error flag cleared, byte 8 is a menu/screen id: 00 = 'easy off, appuyer reset'; 01-09 = idle (no dotted text); 0A = 'parametre de base'; 0B = dots only; 0C = 'periode party'; 0D = 'programme preselectionne'; 0E = 'french' (language item); 0F-1F = nothing. Operating texts (sanitaire/chauffage/post circulation) NOT found in byte 8 00-1F or byte 9 00-7F so far.

Byte 8 = 20..39 (idle, error flag cleared): nothing on the dotted area, the sweep stopped there. Byte 8 menu ids seem to end at 0E.
