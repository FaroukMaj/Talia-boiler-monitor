# Schematics

## System

![System diagram](images/system.svg)

## Wiring

![Wiring diagram](images/wiring.svg)

Connector pins, left to right:

| Pin | Display / keypad | Control board (PCB turned as in the photo) |
|---|---|---|
| 1 | +12 V | +12 V |
| 2 | UART TXD | UART RXD |
| 3 | UART RXD | UART TXD |
| 4 | GND | GND |
| 5 | +5 V | +5 V |

In the author's build the boiler's data lines are 5 V. A 4-channel level shifter has 5 V on its HV side
and the ESP32's 3.3 V on its LV side, and the ESP32 is powered from the connector's +5 V through VIN.
Labels on your boards may differ.

**Never connect +12 V to the ESP32 or the level shifter.** Disconnect the boiler from mains before
working inside it.

![The author's installation](images/wiring.jpg)
