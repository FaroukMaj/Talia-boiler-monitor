/*
 * boiler_link - the ESP32 sits BETWEEN the boiler's control board and its
 * display and bridges the two UART lines:
 *
 *     control board <--UART--> [ ESP32 ] <--UART--> display
 *
 * Every byte from one board is forwarded unchanged to the other, and a copy
 * is decoded (boiler_monitor) and shown on the debug port (programming
 * USB). All of this runs in ONE FreeRTOS task pinned to ONE core, so WiFi,
 * MQTT, the captive portal and the LED (other core) can never stall the
 * serial traffic. Debug text goes through a queue and is written by a
 * low-priority task on the other core, so a slow USB port cannot delay the
 * bridge either.
 *
 * Keypress injection (toward the control board only): the display's frames are
 * forwarded one whole frame at a time (about 26 ms of delay). A key press
 * ORs the key's bit into the next real display frames (same frame rate, so the
 * control board never sees extra traffic); "frame"/"send" replace the next
 * display frame. The real display's own key presses are kept (OR). Nothing is
 * ever injected unless a command asks for it.
 *
 * Set `forward = false` for a listen-only tap (TX pins are then not even
 * assigned, nothing is driven on the boiler lines).
 *
 * Wiring (default pins, all 3.3 V, common GND):
 *   control board TX -> ESP32 BOILER_CTRL_RX_PIN     ESP32 BOILER_CTRL_TX_PIN -> control board RX
 *   display TX       -> ESP32 BOILER_DISP_RX_PIN     ESP32 BOILER_DISP_TX_PIN -> display RX
 */
#ifndef BOILER_LINK_H
#define BOILER_LINK_H

#include "boiler_monitor.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Project pins live in include/boiler_config.h (used when present). */
#if defined(__has_include)
#if __has_include("boiler_config.h")
#include "boiler_config.h"
#endif
#endif

/* Defaults, override with -D build flags. UART1's default pins (GPIO9/10) are
 * the flash pins, hence the remap. GPIO16/17 are not free on WROVER modules. */
#ifndef BOILER_BAUD
#define BOILER_BAUD 9600
#endif
#ifndef BOILER_CTRL_UART
#define BOILER_CTRL_UART 2
#endif
#ifndef BOILER_CTRL_RX_PIN
#define BOILER_CTRL_RX_PIN 16
#endif
#ifndef BOILER_CTRL_TX_PIN
#define BOILER_CTRL_TX_PIN 17
#endif
#ifndef BOILER_DISP_UART
#define BOILER_DISP_UART 1
#endif
#ifndef BOILER_DISP_RX_PIN
#define BOILER_DISP_RX_PIN 25
#endif
#ifndef BOILER_DISP_TX_PIN
#define BOILER_DISP_TX_PIN 26
#endif
#ifndef BOILER_CORE
#define BOILER_CORE 1 /* core dedicated to the serial bridge */
#endif
#ifndef BOILER_FORWARD
#define BOILER_FORWARD 1 /* 1 = bridge the two boards, 0 = listen only (TX pins not assigned) */
#endif
#ifndef BOILER_CONSOLE_BAUD
#define BOILER_CONSOLE_BAUD 115200
#endif

typedef enum {
  BOILER_RAW_OFF = 0,  /* no frame trace */
  BOILER_RAW_CHANGED,  /* print a frame only when it differs from the previous one of that line */
  BOILER_RAW_ALL       /* print every frame of both lines */
} boiler_raw_mode_t;

/* Mirror of the debug text (frame trace, events, command answers) for other
 * outputs, e.g. MQTT. Called one complete line at a time (no '
'), from the
 * log task or the bridge task: it must be quick and must not block. */
typedef void (*boiler_tap_fn)(const char *line, size_t len);

/* Debug I/O hooks (so this file does not depend on Arduino). */
typedef void (*boiler_write_fn)(const char *data, size_t len); /* called from the log task only */
typedef int (*boiler_read_fn)(void);                           /* -1 when no byte is waiting */

typedef struct {
  int ctrl_uart, ctrl_rx_pin, ctrl_tx_pin;  /* UART connected to the control board */
  int disp_uart, disp_rx_pin, disp_tx_pin;  /* UART connected to the display */
  uint32_t baud;
  bool forward;                             /* bridge the two boards (true) or listen only (false) */
  int core;                                 /* core of the bridge task; log task uses the other one */
  int priority;                             /* bridge task priority */
  uint32_t stack_bytes;
  boiler_raw_mode_t raw_mode;
  boiler_write_fn write;
  boiler_read_fn read;
  boiler_config_t monitor;
} boiler_link_config_t;

void boiler_link_config_defaults(boiler_link_config_t *cfg);

/* Installs both UARTs and starts the bridge + log tasks. Returns false (and
 * logs nothing) if a UART could not be set up. */
bool boiler_link_begin(const boiler_link_config_t *cfg);

/* Arduino convenience: starts Serial (BOILER_CONSOLE_BAUD) as the debug port
 * and calls boiler_link_begin() with the defaults above. (boiler_link_arduino.cpp) */
bool boiler_link_begin_arduino(void);

/* Latest decoded state, refreshed every 100 ms by the bridge task. Safe to
 * call from any task. Returns false until the first snapshot exists. */
bool boiler_link_snapshot(boiler_snapshot_t *out);

/* Next monitor event (boot, mode, error, key ...). timeout_ms 0 = do not wait.
 * Safe to call from any task. */
bool boiler_link_next_event(boiler_event_t *ev, uint32_t timeout_ms);

/* Mirror debug text to `fn` (NULL = off). `mode` decides which frames of the
 * trace reach it (default: only changed frames); events and command answers
 * always do. Independent of the console's `raw` mode. */
void boiler_link_set_tap(boiler_tap_fn fn, boiler_raw_mode_t mode);

/* Queue one console command line ("key mode", "bits 4 02 3", "frame 02 0F ...",
 * "status" ...), exactly what can be typed on the USB console. Thread-safe,
 * returns false if the queue is full. The answer is printed to the console and
 * the tap. This is what MQTT "Rx/debug" and the keypress topics use. */
bool boiler_link_command(const char *line);

/* Thread-safe, non-blocking debug output (printf style, add your own '\n').
 * Text is queued and written by the log task; if the queue is full the text
 * is dropped (counted in `stats`). */
void boiler_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void boiler_log_write(const char *s, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* BOILER_LINK_H */
