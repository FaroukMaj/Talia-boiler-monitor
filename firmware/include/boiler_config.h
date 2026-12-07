#ifndef BOILER_CONFIG_H
#define BOILER_CONFIG_H

/*
 * ALL pins of the project, in one place.
 * boiler_link.h includes this file, so the boiler pins below are the ones
 * the bridge really uses (the defaults in boiler_link.h only apply if a
 * macro is missing here).
 */

/* ---- connectivity side (main.cpp) ---- */
#define PIN_LED 5   /* status LED: short flash every 2 s when MQTT is connected, every 10 s when not */
#define PIN_PAIR 22 /* hold HIGH at boot to erase the saved WiFi settings (captive portal again) */

/* ---- boiler side (lib/BoilerLink), 3.3 V logic, common GND ----
 * GPIO16/17 are safe on ESP32-WROOM (esp32dev), NOT on WROVER (PSRAM).
 * Do not use GPIO6-11 (flash), 0/2/12/15 (boot strapping), 1/3 (USB console),
 * 34-39 as TX (input only). */
#define BOILER_CTRL_UART 2
#define BOILER_CTRL_RX_PIN 16 /* control board TX -> ESP32 */
#define BOILER_CTRL_TX_PIN 17 /* ESP32 -> control board RX */

#define BOILER_DISP_UART 1
#define BOILER_DISP_RX_PIN 25 /* display TX -> ESP32 */
#define BOILER_DISP_TX_PIN 26 /* ESP32 -> display RX */

#define BOILER_CORE 1 /* core of the serial bridge; WiFi/MQTT run on the other one */

#endif /* BOILER_CONFIG_H */
