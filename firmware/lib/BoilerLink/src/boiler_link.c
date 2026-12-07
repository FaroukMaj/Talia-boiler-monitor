#include "boiler_link.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "driver/uart.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define LOG_MSG_MAX 200
#define LOG_QUEUE_DEPTH 64
#define EVENT_QUEUE_DEPTH 16
#define CMD_QUEUE_DEPTH 8
#define CMD_MAX 160
#define SNAPSHOT_PERIOD_MS 100
#define PRESS_QUEUE_MAX 64
#define TAP_LINE_MAX 300
#define DSET_MAX 6              /* bytes patched at once by "dset" */
#define DSET_MAX_FRAMES 1200    /* about 4 minutes */
#define DSET_DEFAULT_FRAMES 30  /* about 5 s */
#define STATUS_FRAME_SIZE 25    /* control board -> display status frame, L = 0x14 */

typedef struct {
  uint8_t len;
  bool tap; /* also mirror to the tap (frame traces are tapped separately) */
  char text[LOG_MSG_MAX];
} log_msg_t;

typedef struct {
  uint8_t idx, mask, hold;
} press_t;

static struct {
  boiler_link_config_t cfg;
  boiler_monitor_t mon;
  bool started;
  bool events_log;
  boiler_raw_mode_t raw;
  uint8_t last_raw[2][BOILER_MAX_FRAME];
  uint8_t last_raw_len[2];

  boiler_tap_fn tap;
  boiler_raw_mode_t tap_mode;
  uint8_t last_tap[2][BOILER_MAX_FRAME];
  uint8_t last_tap_len[2];
  char tap_line[TAP_LINE_MAX]; /* log task only */
  size_t tap_line_len;

  QueueHandle_t log_q;
  QueueHandle_t event_q;
  QueueHandle_t cmd_q;
  SemaphoreHandle_t log_mtx;
  SemaphoreHandle_t snap_mtx;
  boiler_snapshot_t snap;
  bool snap_valid;

  uint32_t log_dropped;
  uint32_t event_dropped;
  uint32_t forwarded_ctrl_to_disp;
  uint32_t forwarded_disp_to_ctrl;

  char cmd[CMD_MAX];
  size_t cmd_len;

  /* Key injection on the display -> control board line (see pump_display) */
  uint8_t press_idx;         /* frame byte to modify */
  uint8_t press_mask;        /* bits OR-ed into that byte */
  uint8_t press_left;        /* number of keys frames still to patch (0 = idle, plain forwarding) */
  uint8_t fbuf[BOILER_MAX_FRAME]; /* display frame being assembled */
  uint8_t fpos;              /* bytes in fbuf (0 = between frames) */
  uint8_t flen;              /* total length of the frame being assembled (0 = unknown yet) */
  bool fhold;                /* this frame is held until complete so it can be patched */
  uint32_t flast_ms;         /* time of last byte of a held frame */
  uint32_t injected;         /* frames patched so far */

  bool inject_enabled;
  press_t pq[PRESS_QUEUE_MAX]; /* presses waiting (press_idx/mask/left hold the one in progress) */
  uint8_t pq_head, pq_count;
  uint8_t press_hold;        /* default frames a key is held */
  uint8_t press_gap;         /* frames released between two queued presses */
  uint8_t gap_left;
  uint8_t repl[BOILER_MAX_FRAME]; /* "frame"/"send": replaces the next display frame(s) */
  uint8_t repl_len;
  uint16_t repl_count;

  /* "dset": patch bytes of the control board -> display STATUS frames (display probing, see pump_ctrl) */
  struct {
    uint8_t idx, val;
  } dset[DSET_MAX];
  uint8_t dset_n;
  uint16_t dset_left;  /* frames still to patch, 0 = idle (plain forwarding) */
  uint16_t dset_total; /* frames requested by the last dset command */
  uint32_t dset_done;  /* frames patched so far */
  uint8_t cbuf[BOILER_MAX_FRAME]; /* control board frame being assembled */
  uint8_t cpos, clen;
  bool chold;
  uint32_t clast_ms;
} g;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000ULL); }

/* ------------------------------------------------------------------ log */

static void log_write(const char *s, size_t n, bool tap) {
  if (!g.log_q || !s) return;
  xSemaphoreTake(g.log_mtx, portMAX_DELAY);
  while (n > 0) { /* chunks of one message stay contiguous thanks to the mutex */
    log_msg_t m;
    size_t c = n > LOG_MSG_MAX ? LOG_MSG_MAX : n;
    memcpy(m.text, s, c);
    m.len = (uint8_t)c;
    m.tap = tap;
    if (xQueueSend(g.log_q, &m, 0) != pdTRUE) g.log_dropped++;
    s += c;
    n -= c;
  }
  xSemaphoreGive(g.log_mtx);
}

void boiler_log_write(const char *s, size_t n) { log_write(s, n, true); }

void boiler_logf(const char *fmt, ...) {
  char buf[400];
  va_list ap;
  int n;
  va_start(ap, fmt);
  n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if ((size_t)n >= sizeof buf) n = (int)sizeof buf - 1;
  boiler_log_write(buf, (size_t)n);
}

/* log task: assembles complete lines for the tap */
static void tap_feed_text(const char *s, size_t n) {
  size_t i;
  for (i = 0; i < n; i++) {
    char c = s[i];
    if (c == '\r') continue;
    if (c == '\n') {
      if (g.tap_line_len && g.tap) g.tap(g.tap_line, g.tap_line_len);
      g.tap_line_len = 0;
    } else if (g.tap_line_len < sizeof g.tap_line - 1) {
      g.tap_line[g.tap_line_len++] = c;
      g.tap_line[g.tap_line_len] = '\0';
    }
  }
}

static void log_task(void *arg) {
  log_msg_t m;
  (void)arg;
  for (;;) {
    if (xQueueReceive(g.log_q, &m, portMAX_DELAY) == pdTRUE) {
      if (g.cfg.write) g.cfg.write(m.text, m.len);
      if (m.tap && g.tap) tap_feed_text(m.text, m.len);
    }
  }
}

void boiler_link_set_tap(boiler_tap_fn fn, boiler_raw_mode_t mode) {
  g.tap_mode = mode;
  g.tap = fn;
}

static void log_prefix(char *out, size_t cap, uint32_t t) {
  snprintf(out, cap, "[%lu.%03lu]", (unsigned long)(t / 1000), (unsigned long)(t % 1000));
}

/* --------------------------------------------------- monitor callbacks */

static void on_event(const boiler_event_t *ev, void *user) {
  (void)user;
  if (g.event_q && xQueueSend(g.event_q, ev, 0) != pdTRUE) g.event_dropped++;
  if (g.events_log) {
    char ts[16], js[300];
    log_prefix(ts, sizeof ts, ev->time_ms);
    boiler_event_to_json(ev, js, sizeof js);
    boiler_logf("%s EVENT %s\n", ts, js);
  }
}

static bool frame_passes(boiler_raw_mode_t mode, uint8_t last[2][BOILER_MAX_FRAME], uint8_t *last_len, uint8_t line,
                         const boiler_frame_t *f) {
  if (mode == BOILER_RAW_OFF) return false;
  if (mode == BOILER_RAW_ALL) return true;
  if (last_len[line] == f->size && memcmp(last[line], f->data, f->size) == 0) return false;
  memcpy(last[line], f->data, f->size);
  last_len[line] = f->size;
  return true;
}

static void emit_frame(const char *label, const boiler_frame_t *f, uint8_t line, uint32_t t, bool to_console,
                       bool to_tap) {
  char ts[16], hex[3 * BOILER_MAX_FRAME + 1], sum[96], out[TAP_LINE_MAX + 2];
  size_t i, p = 0;
  int n;
  for (i = 0; i < f->size; i++) p += (size_t)snprintf(hex + p, sizeof hex - p, "%02X ", f->data[i]);
  log_prefix(ts, sizeof ts, t);
  boiler_frame_summary(line, f, sum, sizeof sum);
  n = snprintf(out, TAP_LINE_MAX, "%s %s %s| %s", ts, label, hex, sum);
  if (n < 0) return;
  if (n >= TAP_LINE_MAX) n = TAP_LINE_MAX - 1;
  if (to_tap && g.tap) g.tap(out, (size_t)n);
  if (to_console) {
    out[n] = '\n';
    log_write(out, (size_t)n + 1, false);
  }
}

/* every valid frame as it was RECEIVED (before any injection) */
static void on_frame(uint8_t line, const boiler_frame_t *f, uint32_t t, void *user) {
  bool c = frame_passes(g.raw, g.last_raw, g.last_raw_len, line, f);
  bool p = g.tap && frame_passes(g.tap_mode, g.last_tap, g.last_tap_len, line, f);
  (void)user;
  if (c || p) emit_frame(line == 0 ? "CTRL>DISP" : "DISP>CTRL", f, line, t, c, p);
}

static void reset_monitor(void) {
  boiler_monitor_init(&g.mon, &g.cfg.monitor);
  boiler_monitor_set_event_callback(&g.mon, on_event, NULL);
  boiler_monitor_set_frame_callback(&g.mon, on_frame, NULL);
  memset(g.last_raw_len, 0, sizeof g.last_raw_len);
  memset(g.last_tap_len, 0, sizeof g.last_tap_len);
}

/* ----------------------------------------------------------- console */

static void print_status(void) {
  boiler_snapshot_t s;
  char heat[8] = "?", san[8] = "?";
  boiler_monitor_snapshot(&g.mon, now_ms(), &s);
  if (s.heating_level != 0xFF) snprintf(heat, sizeof heat, "%u", (unsigned)s.heating_level);
  if (s.sanitary_raw != 0xFF) snprintf(san, sizeof san, "%u", (unsigned)s.sanitary_raw);

  boiler_logf("--- boiler status ---\n");
  boiler_logf("mode          : %s\n", boiler_mode_name(s.mode));
  boiler_logf("heating level : %s\n", heat);
  boiler_logf("sanitary raw  : %s\n", san);
  boiler_logf("display text  : '%s'%s\n", s.text, s.blank ? " (blank)" : "");
  if (s.error_active) boiler_logf("error          : %s (%s)\n", s.error_code, boiler_describe_code(s.error_code));
  else boiler_logf("error          : none\n");
  {
    char scr[64], fl[8];
    boiler_snapshot_screen_text(&s, scr, sizeof scr);
    boiler_logf("dotted screen  : %s\n", scr);
    boiler_logf("flame          : %s\n", boiler_snapshot_flame_text(&s, fl, sizeof fl));
    boiler_logf("icons          : error flag %s, info 'i' %s, pressure screen %s, power LED %s\n", s.error_flag ? "on" : "off",
                s.info_screen ? "on" : "off", s.pressure_screen ? "on" : "off", s.power_led ? "on" : "off");
  }
  boiler_logf("boot          : %s, seen %lu time(s)\n", s.in_boot ? "IN PROGRESS" : "idle", (unsigned long)s.boot_count);
  boiler_logf("ctrl->disp    : %s, %lu.%lu frames/s\n", s.ctrl_alive ? "alive" : "NO DATA",
              (unsigned long)(s.ctrl_fps_x10 / 10), (unsigned long)(s.ctrl_fps_x10 % 10));
  boiler_logf("disp->ctrl    : %s, %lu.%lu frames/s\n", s.disp_alive ? "alive" : "NO DATA",
              (unsigned long)(s.disp_fps_x10 / 10), (unsigned long)(s.disp_fps_x10 % 10));
  boiler_logf("keys seen     : dial+ x%lu, mode x%lu\n", (unsigned long)s.dial_plus_count, (unsigned long)s.mode_key_count);
  if (s.wrong_line_frames) boiler_logf("WARNING       : %lu frame(s) on the wrong line - ctrl/disp cables swapped?\n", (unsigned long)s.wrong_line_frames);
}

static void print_stats(void) {
  boiler_logf("--- stats ---\n");
  boiler_logf("ctrl line : frames=%lu checksum_errors=%lu resync_drops=%lu\n",
              (unsigned long)g.mon.cmd_line.parser.frames_ok, (unsigned long)g.mon.cmd_line.parser.checksum_errors,
              (unsigned long)g.mon.cmd_line.parser.resync_drops);
  boiler_logf("disp line : frames=%lu checksum_errors=%lu resync_drops=%lu\n",
              (unsigned long)g.mon.disp_line.parser.frames_ok, (unsigned long)g.mon.disp_line.parser.checksum_errors,
              (unsigned long)g.mon.disp_line.parser.resync_drops);
  boiler_logf("forwarded : ctrl->disp %lu bytes, disp->ctrl %lu bytes (forward=%s)\n",
              (unsigned long)g.forwarded_ctrl_to_disp, (unsigned long)g.forwarded_disp_to_ctrl,
              g.cfg.forward ? "on" : "off");
  boiler_logf("inject    : %s, %lu display frame(s) patched, %u press(es) queued, %u replacement(s) pending, hold=%u gap=%u\n",
              g.inject_enabled ? "on" : "off", (unsigned long)g.injected, (unsigned)g.pq_count, (unsigned)g.repl_count,
              (unsigned)g.press_hold, (unsigned)g.press_gap);
  boiler_logf("dset      : %u frame(s) left, %lu patched toward the display\n", (unsigned)g.dset_left, (unsigned long)g.dset_done);
  boiler_logf("dropped   : log=%lu events=%lu\n", (unsigned long)g.log_dropped, (unsigned long)g.event_dropped);
  boiler_logf("uptime    : %lu s, bridge on core %d, stack free %u bytes\n", (unsigned long)(now_ms() / 1000),
              (int)xPortGetCoreID(), (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

static void print_help(void) {
  boiler_logf("commands: help | status | json | stats | raw off|changed|all | debug off|changed|all | events on|off | reset\n");
  boiler_logf("keys    : key mode|heat+|heat-|san+|san- [n]   short: m h+ h- s+ s- (e.g. 'h+ 9'); console keys without Enter: m + - ] [\n");
  boiler_logf("inject  : press <byte hex> <mask hex> [hold] [n] | frame <hex..> [xN] | send <hex..> [xN] | keytiming <hold> <gap> | inject on|off\n");
  boiler_logf("display : dset <byte 3..21 hex> <value hex> [frames] (patch the control board's status frames toward the DISPLAY) | dset show | dset off\n");
}

#define MODE_KEY_FRAMES 2 /* about 0.4 s at 4.5 frames/s, like a short real press */

static bool valid_key_index(unsigned idx) { return idx >= 3 && idx <= 16; } /* bytes of the 20-byte KEYS frame between type and ETX */

static unsigned queue_press(uint8_t idx, uint8_t mask, uint8_t hold, unsigned count) {
  unsigned i;
  for (i = 0; i < count && g.pq_count < PRESS_QUEUE_MAX; i++) {
    press_t *p = &g.pq[(g.pq_head + g.pq_count) % PRESS_QUEUE_MAX];
    p->idx = idx;
    p->mask = mask;
    p->hold = hold;
    g.pq_count++;
  }
  return i;
}

static bool inject_ready(void) {
  if (!g.cfg.forward) {
    boiler_logf("INJECT refused: listen-only build (BOILER_FORWARD=0)\n");
    return false;
  }
  if (!g.inject_enabled) {
    boiler_logf("INJECT refused: injection is off (type: inject on)\n");
    return false;
  }
  return true;
}

static void cmd_key(boiler_key_t k, unsigned count) {
  const boiler_key_def_t *d = boiler_key_def(k);
  unsigned q;
  if (!inject_ready()) return;
  if (!d || d->mask == 0) {
    boiler_logf("INJECT: key '%s' is not mapped yet (its bit is unknown). Find it with: press <byte hex> <mask hex> [hold] [n]\n",
                d ? d->name : "?");
    return;
  }
  q = queue_press(d->index, d->mask, d->hold, count);
  boiler_logf("INJECT key %s x%u: %u queued, byte %u |= 0x%02X for %u frame(s) each (%s)\n", d->name, count, q,
              (unsigned)d->index, (unsigned)d->mask, (unsigned)d->hold, d->verified ? "verified" : "UNVERIFIED");
}

static int split_args(char *s, char **argv, int max) {
  int n = 0;
  while (*s && n < max) {
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) break;
    argv[n++] = s;
    while (*s && *s != ' ' && *s != '\t') s++;
    if (*s) *s++ = '\0';
  }
  return n;
}

static bool parse_uint(const char *s, int base, unsigned long *out) {
  char *end;
  if (!s || !*s) return false;
  if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
  if (!*s) return false;
  *out = strtoul(s, &end, base);
  return *end == '\0';
}

/* hex bytes from tokens: "02 0F 51" or "020F51" or "0x02"; a token "x5" sets the repeat count */
static bool parse_hex_list(char **argv, int argc, uint8_t *out, size_t cap, size_t *len, unsigned *repeat) {
  int i;
  size_t n = 0;
  *repeat = 1;
  for (i = 0; i < argc; i++) {
    const char *t = argv[i];
    size_t tl = strlen(t);
    unsigned long v;
    if ((t[0] == 'x' || t[0] == 'X') && tl > 1) {
      if (!parse_uint(t + 1, 10, &v) || v == 0 || v > 1000) return false;
      *repeat = (unsigned)v;
      continue;
    }
    if (tl > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) {
      t += 2;
      tl -= 2;
    }
    if (tl == 1) { /* single digit byte */
      char two[3];
      two[0] = '0';
      two[1] = t[0];
      two[2] = '\0';
      if (n >= cap || !parse_uint(two, 16, &v)) return false;
      out[n++] = (uint8_t)v;
      continue;
    }
    if (tl == 0 || (tl % 2) != 0) return false;
    while (tl) {
      char two[3];
      two[0] = t[0];
      two[1] = t[1];
      two[2] = '\0';
      if (n >= cap || !parse_uint(two, 16, &v)) return false;
      out[n++] = (uint8_t)v;
      t += 2;
      tl -= 2;
    }
  }
  *len = n;
  return n > 0;
}

static void fix_frame_checksum(uint8_t *f, size_t total) {
  uint16_t c = boiler_checksum16(f, total);
  f[total - 2] = (uint8_t)(c & 0xFFu);
  f[total - 1] = (uint8_t)(c >> 8);
}

static void handle_command(char *line) {
  char *argv[24];
  int argc = split_args(line, argv, 24);
  boiler_key_t key;
  unsigned long v, v2;
  if (argc == 0) return;

  if (strcasecmp(argv[0], "help") == 0 || strcmp(argv[0], "?") == 0) print_help();
  else if (strcasecmp(argv[0], "status") == 0) print_status();
  else if (strcasecmp(argv[0], "stats") == 0) print_stats();
  else if (strcasecmp(argv[0], "json") == 0) {
    boiler_snapshot_t s;
    char js[900];
    boiler_monitor_snapshot(&g.mon, now_ms(), &s);
    boiler_snapshot_to_json(&s, js, sizeof js);
    boiler_logf("%s\n", js);
  } else if (strcasecmp(argv[0], "raw") == 0 && argc >= 2) {
    if (strcasecmp(argv[1], "off") == 0) { g.raw = BOILER_RAW_OFF; boiler_logf("raw trace off\n"); }
    else if (strcasecmp(argv[1], "changed") == 0) { g.raw = BOILER_RAW_CHANGED; boiler_logf("raw trace: changed frames only\n"); }
    else if (strcasecmp(argv[1], "all") == 0) { g.raw = BOILER_RAW_ALL; boiler_logf("raw trace: all frames\n"); }
    else boiler_logf("raw off|changed|all\n");
  } else if (strcasecmp(argv[0], "debug") == 0 && argc >= 2) {
    if (strcasecmp(argv[1], "off") == 0) { g.tap_mode = BOILER_RAW_OFF; boiler_logf("debug mirror: frames off (events and answers still sent)\n"); }
    else if (strcasecmp(argv[1], "changed") == 0) { g.tap_mode = BOILER_RAW_CHANGED; boiler_logf("debug mirror: changed frames only\n"); }
    else if (strcasecmp(argv[1], "all") == 0) { g.tap_mode = BOILER_RAW_ALL; boiler_logf("debug mirror: all frames\n"); }
    else boiler_logf("debug off|changed|all\n");
  } else if (strcasecmp(argv[0], "events") == 0 && argc >= 2) {
    g.events_log = (strcasecmp(argv[1], "on") == 0);
    boiler_logf("events %s\n", g.events_log ? "on" : "off");
  } else if (strcasecmp(argv[0], "reset") == 0) {
    reset_monitor();
    boiler_logf("monitor reset\n");
  } else if (strcasecmp(argv[0], "inject") == 0) {
    if (argc >= 2) g.inject_enabled = g.cfg.forward && (strcasecmp(argv[1], "on") == 0);
    if (!g.inject_enabled) {
      g.pq_count = 0;
      g.press_left = 0;
      g.gap_left = 0;
      g.repl_count = 0;
      g.dset_left = 0;
      g.dset_n = 0;
    }
    boiler_logf("injection %s\n", g.inject_enabled ? "on" : "off (queues cleared)");
  } else if (strcasecmp(argv[0], "keytiming") == 0) {
    if (argc >= 3 && parse_uint(argv[1], 10, &v) && parse_uint(argv[2], 10, &v2) && v >= 1 && v <= 10 && v2 <= 10) {
      g.press_hold = (uint8_t)v;
      g.press_gap = (uint8_t)v2;
    }
    boiler_logf("key timing: hold=%u gap=%u display frame(s) (one frame is about 0.2 s)\n", (unsigned)g.press_hold,
                (unsigned)g.press_gap);
  } else if (strcasecmp(argv[0], "key") == 0 || boiler_key_parse(argv[0], &key)) {
    int ai = 1;
    unsigned count = 1;
    if (strcasecmp(argv[0], "key") == 0) {
      if (argc < 2 || !boiler_key_parse(argv[1], &key)) {
        boiler_logf("key mode|heat+|heat-|san+|san- [n]\n");
        return;
      }
      ai = 2;
    }
    if (argc > ai && parse_uint(argv[ai], 10, &v) && v >= 1 && v <= PRESS_QUEUE_MAX) count = (unsigned)v;
    cmd_key(key, count);
  } else if (strcasecmp(argv[0], "press") == 0) {
    unsigned hold = g.press_hold, count = 1;
    if (argc < 3 || !parse_uint(argv[1], 16, &v) || !parse_uint(argv[2], 16, &v2) || !valid_key_index((unsigned)v) ||
        v2 == 0 || v2 > 0xFF) {
      boiler_logf("usage: press <byte 3..10 hex> <mask hex> [hold frames] [count]   e.g. 'press 5 01' = dial+\n");
      return;
    }
    if (argc >= 4 && parse_uint(argv[3], 10, &v) && v >= 1 && v <= 60) hold = (unsigned)v; /* a long hold is possible: up to 60 frames */
    if (argc >= 5 && parse_uint(argv[4], 10, &v) && v >= 1 && v <= PRESS_QUEUE_MAX) count = (unsigned)v;
    if (!inject_ready()) return;
    {
      unsigned long idx = 0, mask = 0;
      parse_uint(argv[1], 16, &idx);
      parse_uint(argv[2], 16, &mask);
      boiler_logf("INJECT press: byte %u |= 0x%02X for %u frame(s), %u queued\n", (unsigned)idx, (unsigned)mask, hold,
                  queue_press((uint8_t)idx, (uint8_t)mask, (uint8_t)hold, count));
    }
  } else if (strcasecmp(argv[0], "dset") == 0) {
    if (argc >= 2 && strcasecmp(argv[1], "off") == 0) {
      g.dset_left = 0;
      g.dset_n = 0;
      boiler_logf("DSET off: real frames go to the display again\n");
    } else if (argc >= 2 && strcasecmp(argv[1], "show") == 0) {
      unsigned i;
      boiler_logf("DSET: %u frame(s) left of %u, %lu patched so far\n", (unsigned)g.dset_left, (unsigned)g.dset_total,
                  (unsigned long)g.dset_done);
      for (i = 0; i < g.dset_n; i++) boiler_logf("  byte %u = 0x%02X\n", (unsigned)g.dset[i].idx, (unsigned)g.dset[i].val);
    } else if (argc >= 3 && parse_uint(argv[1], 16, &v) && parse_uint(argv[2], 16, &v2) && v >= 3 && v <= 21 && v2 <= 0xFF) {
      unsigned long frames = DSET_DEFAULT_FRAMES;
      unsigned i;
      if (!inject_ready()) return;
      if (argc >= 4 && (!parse_uint(argv[3], 10, &frames) || frames < 1 || frames > DSET_MAX_FRAMES)) {
        boiler_logf("dset: frames must be 1..%d\n", DSET_MAX_FRAMES);
        return;
      }
      if (g.dset_left == 0) g.dset_n = 0; /* a finished run starts a new set */
      for (i = 0; i < g.dset_n && g.dset[i].idx != (uint8_t)v; i++) {}
      if (i == g.dset_n) {
        if (g.dset_n >= DSET_MAX) { boiler_logf("dset: at most %d bytes at once (dset off to clear)\n", DSET_MAX); return; }
        g.dset_n++;
      }
      g.dset[i].idx = (uint8_t)v;
      g.dset[i].val = (uint8_t)v2;
      g.dset_left = (uint16_t)frames;
      g.dset_total = (uint16_t)frames;
      boiler_logf("DSET: %u byte(s) patched in the next %u status frame(s) to the DISPLAY (byte %u = 0x%02X)\n", (unsigned)g.dset_n,
                  (unsigned)frames, (unsigned)v, (unsigned)v2);
    } else {
      boiler_logf("usage: dset <byte 3..21 hex> <value hex> [frames 1..%d, default %d] | dset show | dset off\n", DSET_MAX_FRAMES,
                  DSET_DEFAULT_FRAMES);
    }
  } else if (strcasecmp(argv[0], "frame") == 0 || strcasecmp(argv[0], "send") == 0) {
    uint8_t b[BOILER_MAX_FRAME];
    size_t n = 0;
    unsigned rep = 1;
    bool fix = (strcasecmp(argv[0], "frame") == 0);
    if (!inject_ready()) return;
    if (!parse_hex_list(argv + 1, argc - 1, b, sizeof b, &n, &rep)) {
      boiler_logf("usage: %s <hex bytes> [xN]   e.g. frame 02 0F 51 3B 00 00 00 04 00 00 00 00 87 00 00 00 00 03\n", argv[0]);
      return;
    }
    if (fix) { /* given: STX, L, ... up to ETX (checksum optional); the checksum is (re)computed */
      size_t total;
      if (b[0] != BOILER_STX || n < 5) {
        boiler_logf("frame must start with 02, then L, type ... up to the 03\n");
        return;
      }
      total = (size_t)b[1] + 5u;
      if (total > BOILER_MAX_FRAME || n < total - 2 || b[total - 3] != BOILER_ETX) {
        boiler_logf("frame: with L=%02X the frame is %u bytes and the 03 must be byte %u; give everything up to the 03\n",
                    (unsigned)b[1], (unsigned)total, (unsigned)(total - 3));
        return;
      }
      fix_frame_checksum(b, total);
      n = total;
    }
    memcpy(g.repl, b, n);
    g.repl_len = (uint8_t)n;
    g.repl_count = (uint16_t)rep;
    boiler_logf("INJECT %s: %u byte(s) will replace the next %u display frame(s)\n", argv[0], (unsigned)n, rep);
  } else {
    boiler_logf("unknown command '%s' (try: help)\n", argv[0]);
  }
}

bool boiler_link_command(const char *line) {
  char buf[CMD_MAX];
  if (!g.started || !line || !g.cmd_q) return false;
  strncpy(buf, line, sizeof buf - 1);
  buf[sizeof buf - 1] = '\0';
  return xQueueSend(g.cmd_q, buf, 0) == pdTRUE;
}

static void poll_commands(void) {
  char buf[CMD_MAX];
  int k;
  for (k = 0; k < 4 && xQueueReceive(g.cmd_q, buf, 0) == pdTRUE; k++) handle_command(buf);
}

/* console keys that act at once, without Enter (only at the start of a line) */
static const char *single_key(int c) {
  switch (c) {
    case 'm': case 'M': return "mode";
    case '+': case '=': return "heating+";
    case '-': return "heating-";
    case ']': return "sanitary+";
    case '[': return "sanitary-";
    default: return NULL;
  }
}

static void poll_console(void) {
  int k;
  if (!g.cfg.read) return;
  for (k = 0; k < 32; k++) {
    int c = g.cfg.read();
    if (c < 0) break;
    if (g.cmd_len == 0) {
      const char *kn = single_key(c);
      boiler_key_t key;
      if (kn && boiler_key_parse(kn, &key)) {
        cmd_key(key, 1);
        continue;
      }
    }
    if (c == '\r' || c == '\n') {
      g.cmd[g.cmd_len] = '\0';
      if (g.cmd_len) handle_command(g.cmd);
      g.cmd_len = 0;
    } else if (g.cmd_len < sizeof g.cmd - 1) {
      g.cmd[g.cmd_len++] = (char)c;
    }
  }
}

/* ------------------------------------------------------ bridge task */

/* Control board -> display, with "dset" display probing.
 * Normally bytes are forwarded at once (the monitor decodes a copy). While a dset
 * is active (dset_left > 0) each STATUS frame is held until complete (about 26 ms
 * at 9600 baud), the chosen bytes are overwritten, the checksum is recomputed and
 * the frame is sent in its place. No frame is added, so the cadence stays the
 * control board's own. The monitor and Tx/MQTT keep seeing the REAL frames. After
 * the requested number of frames the real frames flow again by themselves. */
static void cflush(void) { /* forward what is in cbuf unchanged and reset the framer */
  if (g.cpos) uart_write_bytes((uart_port_t)g.cfg.disp_uart, (const char *)g.cbuf, g.cpos);
  g.cpos = 0;
  g.clen = 0;
  g.chold = false;
}

static void finish_ctrl_frame(uint32_t t) {
  if (g.cpos == STATUS_FRAME_SIZE && g.cbuf[2] == BOILER_TYPE_FROM_COMMAND && g.cbuf[g.cpos - 3] == BOILER_ETX && g.dset_left) {
    unsigned i;
    for (i = 0; i < g.dset_n; i++) g.cbuf[g.dset[i].idx] = g.dset[i].val;
    fix_frame_checksum(g.cbuf, g.cpos);
    g.dset_left--;
    g.dset_done++;
    if (g.dset_total - g.dset_left == 1) { /* show only the first patched frame, not one per frame */
      boiler_frame_t f;
      f.size = g.cpos;
      memcpy(f.data, g.cbuf, g.cpos);
      emit_frame("INJ>DISP ", &f, 0, t, true, g.tap != NULL);
    }
    if (g.dset_left == 0) {
      g.dset_n = 0;
      boiler_logf("DSET finished: real frames go to the display again\n");
    }
  }
  cflush();
}

static int pump_ctrl(void) {
  uint8_t buf[64], out[64];
  uint32_t t;
  int i, n = uart_read_bytes((uart_port_t)g.cfg.ctrl_uart, buf, sizeof buf, 0), o = 0;
  if (n <= 0) return 0;
  t = now_ms();

  for (i = 0; i < n; i++) boiler_monitor_feed_command_line(&g.mon, buf[i], t); /* original bytes */
  if (!g.cfg.forward) return n;

  for (i = 0; i < n; i++) {
    uint8_t b = buf[i];

    if (g.cpos == 0) {
      if (b != BOILER_STX) { out[o++] = b; continue; } /* stray byte between frames */
      g.chold = g.inject_enabled && g.dset_left > 0;
      if (!g.chold) { out[o++] = b; g.cpos = 1; g.clen = 0; continue; } /* plain forwarding, still tracking the frame */
      g.cbuf[0] = b;
      g.cpos = 1;
      g.clen = 0;
      g.clast_ms = t;
      continue;
    }

    if (g.chold) {
      g.cbuf[g.cpos++] = b;
      g.clast_ms = t;
    } else {
      out[o++] = b;
      g.cpos++;
    }
    if (g.cpos == 2) {
      if (b > BOILER_MAX_LEN_BYTE) { /* not a plausible length: give up on this frame */
        if (g.chold) { uart_write_bytes((uart_port_t)g.cfg.disp_uart, (const char *)out, (size_t)o); o = 0; cflush(); }
        g.cpos = 0; g.clen = 0; g.chold = false;
        continue;
      }
      g.clen = (uint8_t)(b + 5);
    }
    if (g.clen && g.cpos >= g.clen) {
      if (g.chold) {
        if (o) { uart_write_bytes((uart_port_t)g.cfg.disp_uart, (const char *)out, (size_t)o); o = 0; }
        finish_ctrl_frame(t);
      }
      g.cpos = 0; g.clen = 0; g.chold = false;
    }
  }
  if (o) uart_write_bytes((uart_port_t)g.cfg.disp_uart, (const char *)out, (size_t)o);
  g.forwarded_ctrl_to_disp += (uint32_t)n;
  return n;
}

/* Display -> control board with key injection.
 * Normally bytes are forwarded at once, exactly like pump(). When a key press
 * is pending (press_left > 0), the NEXT frame that starts on a clean frame
 * boundary is held until complete (about 21 ms at 9600 baud), the key bit is
 * OR-ed into it, the checksum is recomputed and it is sent in place of the
 * original. No extra frame is ever added, so the frame rate stays the display's
 * own and the line never has two drivers. */
#define KEYS_FRAME_SIZE 20 /* L = 0x0F */

static void flush_frame_raw(void) { /* forward what is in fbuf unchanged and reset the framer */
  if (g.fpos) uart_write_bytes((uart_port_t)g.cfg.ctrl_uart, (const char *)g.fbuf, g.fpos);
  g.fpos = 0;
  g.flen = 0;
  g.fhold = false;
}

/* Decide at the start of a display frame whether it must be held (patched or replaced).
 * Takes the next queued press when the previous one and the release gap are over. */
static bool want_hold(void) {
  if (!g.inject_enabled) return false;
  if (g.press_left == 0 && g.gap_left == 0 && g.pq_count > 0) {
    press_t *p = &g.pq[g.pq_head];
    g.press_idx = p->idx;
    g.press_mask = p->mask;
    g.press_left = p->hold;
    g.pq_head = (uint8_t)((g.pq_head + 1) % PRESS_QUEUE_MAX);
    g.pq_count--;
  }
  return g.press_left > 0 || g.repl_count > 0;
}

static void finish_held_frame(uint32_t t) {
  bool keys = (g.fpos == KEYS_FRAME_SIZE && g.fbuf[2] == BOILER_TYPE_FROM_DISPLAY && g.fbuf[g.fpos - 3] == BOILER_ETX);
  bool done = false;

  if (keys && g.repl_count) { /* "frame"/"send": the whole frame is replaced, the display's cadence is kept */
    memcpy(g.fbuf, g.repl, g.repl_len);
    g.fpos = g.repl_len;
    g.repl_count--;
    done = true;
  } else if (keys && g.press_left && g.press_idx > 2 && g.press_idx < g.fpos - 3) {
    uint16_t c;
    g.fbuf[g.press_idx] |= g.press_mask;
    if (g.press_idx == 5) boiler_monitor_note_heating_click(&g.mon, t); /* our own clicks are not seen on the display line */
    c = boiler_checksum16(g.fbuf, g.fpos);
    g.fbuf[g.fpos - 2] = (uint8_t)(c & 0xFFu);
    g.fbuf[g.fpos - 1] = (uint8_t)(c >> 8);
    if (--g.press_left == 0 && g.pq_count > 0) g.gap_left = g.press_gap; /* release before the next press */
    done = true;
  }
  if (done) {
    boiler_frame_t f;
    g.injected++;
    f.size = g.fpos;
    memcpy(f.data, g.fbuf, g.fpos);
    emit_frame("INJ>CTRL ", &f, 1, t, true, g.tap != NULL);
  }
  flush_frame_raw();
}

static int pump_display(void) {
  uint8_t buf[64], out[64];
  uint32_t t;
  int i, n = uart_read_bytes((uart_port_t)g.cfg.disp_uart, buf, sizeof buf, 0), o = 0;
  if (n <= 0) return 0;
  t = now_ms();

  if (!g.cfg.forward) {
    for (i = 0; i < n; i++) boiler_monitor_feed_display_line(&g.mon, buf[i], t);
    return n;
  }

  for (i = 0; i < n; i++) {
    uint8_t b = buf[i];
    boiler_monitor_feed_display_line(&g.mon, b, t); /* monitor sees the original bytes */

    if (g.fpos == 0) {
      if (b != BOILER_STX) { out[o++] = b; continue; } /* stray byte between frames */
      g.fhold = want_hold();
      if (!g.fhold) { out[o++] = b; g.fpos = 1; g.flen = 0; continue; } /* plain forwarding, still tracking the frame */
      g.fbuf[0] = b;
      g.fpos = 1;
      g.flen = 0;
      g.flast_ms = t;
      continue;
    }

    /* inside a frame */
    if (g.fhold) {
      g.fbuf[g.fpos++] = b;
      g.flast_ms = t;
    } else {
      out[o++] = b;
      g.fpos++;
    }
    if (g.fpos == 2) {
      if (b > BOILER_MAX_LEN_BYTE) { /* not a plausible length: give up on this frame */
        if (g.fhold) { uart_write_bytes((uart_port_t)g.cfg.ctrl_uart, (const char *)out, (size_t)o); o = 0; flush_frame_raw(); }
        g.fpos = 0; g.flen = 0; g.fhold = false;
        continue;
      }
      g.flen = (uint8_t)(b + 5);
    }
    if (g.flen && g.fpos >= g.flen) {
      if (g.fhold) {
        if (o) { uart_write_bytes((uart_port_t)g.cfg.ctrl_uart, (const char *)out, (size_t)o); o = 0; }
        finish_held_frame(t);
      } else if (g.gap_left) {
        g.gap_left--; /* a plain frame passed while the key is released */
      }
      g.fpos = 0; g.flen = 0; g.fhold = false;
    }
  }
  if (o) uart_write_bytes((uart_port_t)g.cfg.ctrl_uart, (const char *)out, (size_t)o);
  g.forwarded_disp_to_ctrl += (uint32_t)n;
  return n;
}

/* A held frame must never stall the line if the rest of it does not arrive. */
static void check_held_timeout(uint32_t t) {
  if (g.fhold && g.fpos && (uint32_t)(t - g.flast_ms) > 60) {
    flush_frame_raw();
    boiler_logf("INJECT: partial display frame flushed unchanged (timeout)\n");
  }
}

static void publish_snapshot(uint32_t t) {
  boiler_snapshot_t s;
  boiler_monitor_snapshot(&g.mon, t, &s);
  xSemaphoreTake(g.snap_mtx, portMAX_DELAY);
  g.snap = s;
  g.snap_valid = true;
  xSemaphoreGive(g.snap_mtx);
}

static void boiler_task(void *arg) {
  uint32_t last_snap = 0;
  (void)arg;
  for (;;) {
    int got = pump_ctrl();
    got += pump_display();

    {
      uint32_t t = now_ms();
      check_held_timeout(t);
      if (g.chold && g.cpos && (uint32_t)(t - g.clast_ms) > 60) { /* never stall the line on a partial frame */
        cflush();
        boiler_logf("DSET: partial control frame flushed unchanged (timeout)\n");
      }
      boiler_monitor_update(&g.mon, t);
      if ((uint32_t)(t - last_snap) >= SNAPSHOT_PERIOD_MS) {
        last_snap = t;
        publish_snapshot(t);
      }
    }
    poll_console();
    poll_commands();
    if (got == 0) vTaskDelay(1); /* 1 ms tick: about one byte time at 9600 baud */
  }
}

/* ------------------------------------------------------------ public */

void boiler_link_config_defaults(boiler_link_config_t *cfg) {
  memset(cfg, 0, sizeof(*cfg));
  cfg->ctrl_uart = BOILER_CTRL_UART;
  cfg->ctrl_rx_pin = BOILER_CTRL_RX_PIN;
  cfg->ctrl_tx_pin = BOILER_CTRL_TX_PIN;
  cfg->disp_uart = BOILER_DISP_UART;
  cfg->disp_rx_pin = BOILER_DISP_RX_PIN;
  cfg->disp_tx_pin = BOILER_DISP_TX_PIN;
  cfg->baud = BOILER_BAUD;
  cfg->forward = (BOILER_FORWARD != 0);
  cfg->core = BOILER_CORE;
  cfg->priority = 5;
  cfg->stack_bytes = 8192;
  cfg->raw_mode = BOILER_RAW_ALL;
  boiler_config_defaults(&cfg->monitor);
}

static bool setup_uart(int port, int rx, int tx, uint32_t baud, bool forward) {
  uart_config_t c;
  memset(&c, 0, sizeof c);
  c.baud_rate = (int)baud;
  c.data_bits = UART_DATA_8_BITS;
  c.parity = UART_PARITY_DISABLE;
  c.stop_bits = UART_STOP_BITS_1;
  c.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;

  if (uart_driver_install((uart_port_t)port, 1024, forward ? 1024 : 0, 0, NULL, 0) != ESP_OK) return false;
  if (uart_param_config((uart_port_t)port, &c) != ESP_OK) return false;
  /* listen-only: the TX pin is not assigned, nothing is driven */
  if (uart_set_pin((uart_port_t)port, forward ? tx : UART_PIN_NO_CHANGE, rx, UART_PIN_NO_CHANGE,
                   UART_PIN_NO_CHANGE) != ESP_OK) return false;
  return true;
}

bool boiler_link_begin(const boiler_link_config_t *cfg) {
  int other_core;
  if (g.started || !cfg) return false;
  if (cfg->ctrl_rx_pin < 0 || cfg->disp_rx_pin < 0 || cfg->ctrl_uart == cfg->disp_uart) return false;
  if (cfg->forward && (cfg->ctrl_tx_pin < 0 || cfg->disp_tx_pin < 0)) return false;

  g.cfg = *cfg;
  g.raw = cfg->raw_mode;
  g.events_log = true;
  g.tap_mode = BOILER_RAW_CHANGED;
  g.inject_enabled = cfg->forward;
  g.press_hold = MODE_KEY_FRAMES;
  g.press_gap = 1; /* 1 frame pressed + 1 released = a dial click every ~0.25 s */
  reset_monitor();

  g.log_q = xQueueCreate(LOG_QUEUE_DEPTH, sizeof(log_msg_t));
  g.event_q = xQueueCreate(EVENT_QUEUE_DEPTH, sizeof(boiler_event_t));
  g.cmd_q = xQueueCreate(CMD_QUEUE_DEPTH, CMD_MAX);
  g.log_mtx = xSemaphoreCreateMutex();
  g.snap_mtx = xSemaphoreCreateMutex();
  if (!g.log_q || !g.event_q || !g.cmd_q || !g.log_mtx || !g.snap_mtx) return false;

  if (!setup_uart(cfg->ctrl_uart, cfg->ctrl_rx_pin, cfg->ctrl_tx_pin, cfg->baud, cfg->forward)) return false;
  if (!setup_uart(cfg->disp_uart, cfg->disp_rx_pin, cfg->disp_tx_pin, cfg->baud, cfg->forward)) return false;

  other_core = (cfg->core == 0) ? 1 : 0;
  g.started = true;
  xTaskCreatePinnedToCore(log_task, "boiler_log", 3072, NULL, 2, NULL, other_core);
  xTaskCreatePinnedToCore(boiler_task, "boiler", cfg->stack_bytes, NULL, cfg->priority, NULL, cfg->core);

  boiler_logf("\nBoilerLink: %s, %lu baud, bridge task on core %d\n",
              cfg->forward ? "BRIDGE (control board <-> ESP32 <-> display)" : "LISTEN ONLY", (unsigned long)cfg->baud,
              cfg->core);
  boiler_logf("  control board: UART%d RX=GPIO%d TX=GPIO%d\n", cfg->ctrl_uart, cfg->ctrl_rx_pin, cfg->ctrl_tx_pin);
  boiler_logf("  display      : UART%d RX=GPIO%d TX=GPIO%d\n", cfg->disp_uart, cfg->disp_rx_pin, cfg->disp_tx_pin);
  print_help();
  return true;
}

bool boiler_link_snapshot(boiler_snapshot_t *out) {
  bool ok;
  if (!g.started) return false;
  xSemaphoreTake(g.snap_mtx, portMAX_DELAY);
  ok = g.snap_valid;
  if (ok) *out = g.snap;
  xSemaphoreGive(g.snap_mtx);
  return ok;
}

bool boiler_link_next_event(boiler_event_t *ev, uint32_t timeout_ms) {
  if (!g.started) return false;
  return xQueueReceive(g.event_q, ev, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}
