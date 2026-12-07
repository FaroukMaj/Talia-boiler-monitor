# 32WBC: ESP32 Wi-Fi controller for a Chaffoteaux boiler

An ESP32 that listens to the serial link between the **control board** and the **display** of a
Chaffoteaux boiler (observed on a Talia Green), decodes it, and lets you read and control the boiler
over **MQTT**.

By **Farouk Majdoub**. Open source under AGPL-3.0, see [License](#license).

> **Made partly with AI.** This code was written partially with Claude, Anthropic's AI. **Test it
> before you leave it connected:** watch the boiler while you try each function, and keep a way to put
> the original wires back.

> **Unofficial project, use at your own risk.** It is not affiliated with or endorsed by Chaffoteaux.
> The ESP32 only connects to the serial link between the two boards. Gas control and safety stay with
> the boiler's own control board. A **badly installed** device is still a risk: there is mains voltage
> inside the boiler, a wrong connection can damage the boards, and opening the boiler may void the
> warranty or be restricted where you live. If you are not qualified, ask someone who is.

## This is not a dry contact thermostat

Most "smart boiler" add-ons are a relay on the boiler's thermostat terminals that can only call for
heat or stop calling. **32WBC is not that.** It connects to the data link between the control board
and the display, so it reads what the boiler reports and changes settings as the keypad would.

| | Dry contact thermostat | 32WBC |
|---|---|---|
| Connects to | the thermostat terminals | the display's data link, inside the boiler |
| Controls | heat demand on or off | mode, heating and hot water temperatures |
| Reads from the boiler | nothing | temperature, flame, errors, display text |
| Measures room temperature | usually | **no** |
| Schedules | usually | **no**, add them in your MQTT or home automation software |

It does not replace a room thermostat and has no relay for the thermostat terminals.

## Photos

| Installed on a Talia Green | The boiler's display |
|---|---|
| <img src="docs/images/boiler.jpg" alt="Boiler with the Wi-Fi antenna" width="360"> | <img src="docs/images/display.jpg" alt="Boiler display" width="360"> |

| ESP32 inside the boiler | Web app |
|---|---|
| <img src="docs/images/wiring.jpg" alt="ESP32 board wired next to the control board" width="460"> | <img src="docs/images/webapp.png" alt="Web app boiler page" width="240"> |

## What it does

- Reads the mode (winter, summer, antifreeze, off), boiler temperature, setpoints, flame, error code
  and the text on the display's dotted line.
- Sets the mode and the heating and hot water temperatures by pressing the display's own keys: it only
  modifies frames the real display already sends.
- Publishes every value over MQTT, only when it changes.
- Wi-Fi setup through a captive portal, debug console on USB.

## Status

| Feature | State |
|---|---|
| Frame format and checksum | Confirmed |
| Mode, boiler temperature, hot water setpoint, flame icon, "chauffage" state | Confirmed on a real boiler |
| MQTT state publishing, `SYNC` | Confirmed on a real boiler |
| Mode and temperature commands over MQTT | Confirmed on a real boiler |
| Other key injection (ON/OFF, raw keys) | Tested on a test bench |
| Temperature commands (`+1`, `-1`, absolute target) in the current version | Confirmed on a real boiler |
| `Post Circ Chge` and `sanitaire` screen texts | Observed by eye, decoding not yet verified on a real boiler |
| Flame bars | Only values 1 to 3 seen |
| Other operating states (first ignition attempt, etc.) | Unknown |

Other boiler models may use a different protocol. Compare your own captures with
[docs/protocol.md](docs/protocol.md) before sending anything.

## Hardware

Schematics and connector pinout: [docs/wiring.md](docs/wiring.md).

- ESP32 development board (`esp32dev`, WROOM module). On WROVER modules GPIO16/17 are not available.
- Both boiler lines are UART, **9600 baud, 8N1**.

> **Measure the voltage of the boiler lines before connecting anything.** ESP32 pins accept 3.3 V
> only. If the lines run higher you need level shifting or a divider on the inputs, and the ESP32's
> 3.3 V output must be high enough for the receiving board.

### Wiring: tap the status line, bridge the key line

| Connection | Wiring |
|---|---|
| control board TX → display RX | original direct wire, with a tap to GPIO16 |
| display TX → control board RX | through the ESP32: GPIO25 in, GPIO17 out |
| common ground | GND |

Both data connections to the ESP32 go through the level shifter, see [docs/wiring.md](docs/wiring.md).
The display keeps updating even without the ESP32. The keys of the display only work while the ESP32
is running.

### Listen only

Build with `-DBOILER_FORWARD=0` in `firmware/platformio.ini`. The TX pins are not assigned, so nothing is
driven on the boiler lines. **Do not cut any wire for this build:** leave both original connections in
place and only tap them (control board TX to GPIO16, display TX to GPIO25). With the key line cut, a
listen only build would leave the display's keys dead. This is the safest first step.

Pins are set in [firmware/include/boiler_config.h](firmware/include/boiler_config.h): status LED on GPIO5, and GPIO22
held high at boot erases the saved Wi-Fi settings.

## Build and install

1. Install [Visual Studio Code](https://code.visualstudio.com/), then add the **PlatformIO IDE**
   extension from its Extensions panel.
2. In VS Code choose **File → Open Folder** and open the `firmware/` folder.
3. Copy `include/secrets.example.h`, name the copy `include/secrets.h` and complete it:

   | Setting | Enter |
   |---|---|
   | `mqtt_server` | your MQTT broker's name or IP address |
   | `ID_Device` | an ID for your device, for example `BOILER001` |
   | `Client_Num`, `Pass_Cli` | your MQTT user and password |
   | `Topic_Rx`, `Topic_Tx` | your ID followed by `/Rx` and `/Tx` |
   | `AP_Password` | a password for the Wi-Fi setup network, 8 characters or more |

4. Connect the ESP32 by USB and flash it with **PlatformIO: Upload** (the → button in the bottom bar).
5. On first start the ESP32 opens a Wi-Fi access point named after your device ID. Join it with your
   access point password and enter your Wi-Fi settings.

> `secrets.h` and the compiled `firmware.bin` contain your passwords. Do not share or commit them.

## Using it over MQTT

| Topic | Example | Meaning |
|---|---|---|
| `<ID>/Rx` | `SYNC` | send all values again |
| `<ID>/Rx/Mode` | `winter` | set the mode |
| `<ID>/Rx/heater/temp` | `54` | set the heating temperature (40 to 82 °C) |
| `<ID>/Rx/sanitaire/temp` | `48` | set the hot water temperature (36 to 60 °C) |
| `<ID>/Rx/heater` | `+1` | one degree up |
| `<ID>/Tx/Temp` | `37` | boiler temperature |
| `<ID>/Tx/Screen` | `state: chauffage` | what the display is showing |

Full reference: [docs/mqtt.md](docs/mqtt.md).

**Security:** the connection is plain MQTT without encryption, and anyone who can publish to your
broker can change the settings or switch the boiler off. Keep the broker on a trusted network, use
strong credentials and never expose it to the internet.

## Web app

A small Node.js app with a passcode, a list of your boilers and a copy of the boiler's display.
See [webapp/README.md](webapp/README.md). To try it without a boiler: `npm install`, then `npm run demo`
in `webapp/`. Reading values has been tried on a real boiler. Its mode and temperature controls have been tested
with a simulated one; the same MQTT commands work on a real boiler from another app.

## USB debug console

115200 baud. It shows the frames of both lines with a decoded summary. Type `help` for the commands.
The raw injection commands (`press`, `frame`, `send`, `dset`) can send arbitrary data to the boards:
use them on a test bench only. `dset` can change settings stored in the display, such as its language.

## Layout

| Path | Content |
|---|---|
| `firmware/src/main.cpp` | Wi-Fi, MQTT, LED, mode and temperature jobs |
| `firmware/lib/BoilerLink/` | UART bridge, frame parser, decoders, key injection, console |
| `firmware/include/` | pins and the example secrets file |
| `webapp/` | web app to monitor and control the boiler |
| `docs/` | protocol, MQTT reference, display message table |

## Join in

- **Tried it on your boiler?** Open an issue with the model and whether it worked.
- **Found a new state or screen?** Send the frames and what the display showed.
- **Improved the code?** Pull requests are welcome, see [CONTRIBUTING.md](CONTRIBUTING.md).

## Disclaimer

- This is an independent hobby project, not affiliated with, approved or supported by Chaffoteaux or
  Ariston. Product names belong to their owners and are used only to say what it was tried on.
- It is provided **as is, without any warranty**. You build, install and use it at your own risk. I
  accept no liability for damage, injury, loss of heating or hot water, or other costs, as far
  as the law allows.
- Opening the boiler exposes mains voltage and gas components. Disconnect the power first, and use a
  qualified technician if you are not one. Local rules may restrict who may open a boiler.
- Changing the wiring may void your warranty or affect your insurance and maintenance contract.
- It is not a safety device. Do not rely on it for frost protection, alarms or anything that could
  cause harm if it stops working, loses Wi-Fi or shows a wrong value.

## License

[GNU Affero General Public License v3.0](LICENSE). Copyright 2026 Farouk Majdoub.

You may use, modify, share and sell it. If you distribute it, or let people use a modified version
over a network, you must make your source code available to them under the same license. The
[LICENSE](LICENSE) text is what applies.

Third-party libraries (PubSubClient, WiFiManager, the Arduino core for ESP32) keep their own
licenses.
