/*
 * BoilerLink monitor: turns the two byte streams into diagnostics
 * (mode, levels, error code, boot detection, key events, link health).
 *
 * Feed every received byte of each line together with a millisecond
 * timestamp; call boiler_monitor_update() regularly (e.g. every loop).
 * The monitor never transmits anything.
 */
#ifndef BOILER_MONITOR_H
#define BOILER_MONITOR_H

#include "boiler_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint32_t link_timeout_ms;  /* line is "lost" after this much silence (default 2000) */
  uint32_t boot_grace_ms;    /* after a HELLO frame, ignore Err/201 boot codes (default 8000) */
  uint32_t error_window_ms;  /* Err and a code must both be seen within this (default 6000) */
} boiler_config_t;

typedef enum {
  BOILER_EV_BOOT = 0,      /* HELLO frame seen: the command board just powered up */
  BOILER_EV_MODE_CHANGED,  /* value = boiler_mode_t */
  BOILER_EV_HEATING_LEVEL, /* value = new heating level */
  BOILER_EV_SANITARY_RAW,  /* value = new sanitary raw digit */
  BOILER_EV_ERROR_APPEARED,/* text = code */
  BOILER_EV_ERROR_CHANGED, /* text = new code */
  BOILER_EV_ERROR_CLEARED, /* text = previous code */
  BOILER_EV_KEY_DIAL_PLUS,
  BOILER_EV_KEY_MODE,
  BOILER_EV_KEY_UNKNOWN,   /* value = unknown key bits */
  BOILER_EV_KEY_HEATING,   /* heating dial turned, value = signed steps (int8) */
  BOILER_EV_KEY_SANITARY,  /* sanitary dial turned, value = signed steps (int8) */
  BOILER_EV_LINK_LOST,     /* value = 0 command line, 1 display line */
  BOILER_EV_LINK_UP        /* value = 0 command line, 1 display line */
} boiler_event_type_t;

typedef struct {
  boiler_event_type_t type;
  uint32_t time_ms;
  char text[4];
  uint8_t value;
} boiler_event_t;

typedef void (*boiler_event_cb_t)(const boiler_event_t *ev, void *user);

/* line: 0 = command board -> display, 1 = display -> command board */
typedef void (*boiler_frame_cb_t)(uint8_t line, const boiler_frame_t *f, uint32_t now_ms, void *user);

typedef struct {
  boiler_parser_t parser;
  bool seen;               /* at least one valid frame so far */
  bool alive;
  uint32_t last_frame_ms;
  uint32_t frames;
  uint32_t win_start_ms;
  uint32_t win_frames;
  uint32_t fps_x10;        /* frames per second * 10, refreshed every second */
} boiler_line_t;

/* All fields below the configuration are state for reading; do not write. */
typedef struct {
  boiler_config_t cfg;
  boiler_event_cb_t event_cb;
  void *event_user;
  boiler_frame_cb_t frame_cb;
  void *frame_user;

  boiler_line_t cmd_line;   /* command board -> display */
  boiler_line_t disp_line;  /* display -> command board */

  bool status_valid;
  boiler_status_t status;   /* last STATUS frame */
  boiler_mode_t mode;
  uint8_t heating_level;    /* 0xFF = not known yet */
  uint8_t sanitary_raw;     /* 0xFF = not known yet */

  bool in_boot;
  uint32_t boot_start_ms;
  uint32_t boot_count;

  bool error_active;
  char error_code[4];       /* valid while error_active */
  bool err_text_seen;
  bool code_seen;
  char last_code[4];
  uint32_t last_err_text_ms;
  uint32_t last_code_ms;

  uint32_t dial_plus_count;
  uint32_t mode_key_count;
  bool prev_dial;
  bool prev_mode_key;
  uint8_t prev_unknown_bits;

  uint32_t wrong_line_frames; /* frames that belong on the other line (wiring swapped?) */

  /* temperatures in deg C from the display's 7-segment text, -1 = not known yet */
  int16_t actual_c;           /* boiler temperature */
  int16_t heat_set_c;         /* selected heating setpoint (known after the first heating dial click, real or injected) */
  int16_t san_set_c;          /* selected sanitary setpoint (known at once from data channel 8) */
  uint8_t flame_bars;         /* last channel-1 value (flame bars while the flame icon is lit) */
  bool heat_key_seen;
  uint32_t last_heat_key_ms;  /* last heating dial click, from the display or injected by us */
} boiler_monitor_t;

/* Tell the monitor a heating dial click was injected (the display line never shows our own clicks). */
void boiler_monitor_note_heating_click(boiler_monitor_t *m, uint32_t now_ms);

void boiler_config_defaults(boiler_config_t *cfg);
void boiler_monitor_init(boiler_monitor_t *m, const boiler_config_t *cfg /* nullable */);
void boiler_monitor_set_event_callback(boiler_monitor_t *m, boiler_event_cb_t cb, void *user);
void boiler_monitor_set_frame_callback(boiler_monitor_t *m, boiler_frame_cb_t cb, void *user);

void boiler_monitor_feed_command_line(boiler_monitor_t *m, uint8_t byte, uint32_t now_ms);
void boiler_monitor_feed_display_line(boiler_monitor_t *m, uint8_t byte, uint32_t now_ms);
void boiler_monitor_update(boiler_monitor_t *m, uint32_t now_ms);

/* ---- Snapshot + text/JSON reporting (boiler_report.c) -------------------
 * "ctrl" = the control (command) board, "disp" = the display board.
 * A snapshot is a small copy that is safe to hand to another task. */
typedef struct {
  uint32_t uptime_ms;
  boiler_mode_t mode;
  uint8_t heating_level;      /* 0xFF = not known yet */
  uint8_t sanitary_raw;       /* 0xFF = not known yet */
  char text[4];               /* last display text, "" if none */
  bool blank;                 /* display blank (off or boot) */
  bool error_active;
  char error_code[4];
  bool in_boot;
  uint32_t boot_count;
  bool ctrl_alive, disp_alive;
  uint32_t ctrl_fps_x10, disp_fps_x10;
  uint32_t ctrl_frames, disp_frames;
  uint32_t ctrl_checksum_errors, disp_checksum_errors;
  uint32_t dial_plus_count, mode_key_count;
  uint32_t wrong_line_frames;
  /* from the last status frame (see boiler_status_t); all false/0 until one was seen */
  uint8_t message_index;      /* byte 9 */
  bool message_on_screen;     /* the dotted area shows message_index (error screen) */
  bool power_led;
  bool flame_icon;            /* confirmed on a real boiler */
  bool no_flame_icon;         /* bench only */
  bool pressure_screen;
  uint8_t flame_level;        /* flame bars from data channel 1, shown while the flame icon is lit */
  int16_t actual_c, heat_set_c, san_set_c; /* deg C, -1 = not known (see boiler_monitor_t) */
  bool error_flag;            /* byte 11 = C0: repair icon + error code */
  bool info_screen;           /* the "i" icon: dotted area shows the info list */
  uint8_t temp_for;           /* 0 none, 1 home icon (heating), 2 droplet icon (sanitary) next to temp_c */
  int16_t temp_c;             /* number on the digit display with the "c" icon lit, -1 = none */
} boiler_snapshot_t;

void boiler_monitor_snapshot(const boiler_monitor_t *m, uint32_t now_ms, boiler_snapshot_t *out);

/* All three return the number of characters written (without the NUL). */
size_t boiler_snapshot_to_json(const boiler_snapshot_t *s, char *buf, size_t cap);
size_t boiler_event_to_json(const boiler_event_t *ev, char *buf, size_t cap);
/* One-line human summary of a frame, e.g. "STATUS text='Err' mode=winter heat=1 san=6". */
size_t boiler_frame_summary(uint8_t line, const boiler_frame_t *f, char *buf, size_t cap);

const char *boiler_event_name(boiler_event_type_t t);

/* Human description of a display code. Only what is verified or clearly
 * labelled as unverified; returns "unknown code" otherwise. */
const char *boiler_describe_code(const char *code);

/* Text the display's dotted area shows for byte 9 of the status frame (the display's error list,
 * bench-measured, docs/display_messages.md). NULL = not named yet / out of range. */
const char *boiler_describe_message(uint8_t index);

/* Info-list text for byte 9 = 0x41..0x7A (what the "i" key browses). Bench-measured with the display set to
 * FRENCH, so the words are French. NULL = not named. */
const char *boiler_describe_info(uint8_t index);

/* What the dotted area shows now, in one string: "info: ...", "error: ...", "state: ..." or "none".
 * Returns the length written. */
size_t boiler_snapshot_screen_text(const boiler_snapshot_t *s, char *out, size_t cap);

/* Flame as text: "off", or "1".."6" (bars), or "on" when the flame icon is lit with 0 bars. */
const char *boiler_snapshot_flame_text(const boiler_snapshot_t *s, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* BOILER_MONITOR_H */
