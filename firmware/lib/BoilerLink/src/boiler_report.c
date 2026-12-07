#include <stdio.h>
#include <string.h>

#include "boiler_monitor.h"

void boiler_monitor_snapshot(const boiler_monitor_t *m, uint32_t now_ms, boiler_snapshot_t *s) {
  memset(s, 0, sizeof(*s));
  s->uptime_ms = now_ms;
  s->mode = m->mode;
  s->heating_level = m->heating_level;
  s->sanitary_raw = m->sanitary_raw;
  if (m->status_valid) {
    memcpy(s->text, m->status.text, sizeof(s->text));
    s->blank = m->status.placeholder;
    s->message_index = m->status.message_index;
    s->message_on_screen = m->status.error_screen;
    s->power_led = m->status.power_led;
    s->flame_icon = m->status.flame_icon;
    s->no_flame_icon = m->status.no_flame_icon;
    s->pressure_screen = m->status.pressure_screen;
    s->flame_level = m->flame_bars;
    s->error_flag = m->status.error_flag;
    s->info_screen = m->status.info_screen;
  }
  s->temp_c = m->status_valid ? m->status.temp_c : -1;
  s->temp_for = m->status_valid ? m->status.temp_for : 0;
  s->actual_c = m->actual_c;
  s->heat_set_c = m->heat_set_c;
  s->san_set_c = m->san_set_c;
  s->error_active = m->error_active;
  memcpy(s->error_code, m->error_code, sizeof(s->error_code));
  s->in_boot = m->in_boot;
  s->boot_count = m->boot_count;
  s->ctrl_alive = m->cmd_line.alive;
  s->disp_alive = m->disp_line.alive;
  s->ctrl_fps_x10 = m->cmd_line.fps_x10;
  s->disp_fps_x10 = m->disp_line.fps_x10;
  s->ctrl_frames = m->cmd_line.parser.frames_ok;
  s->disp_frames = m->disp_line.parser.frames_ok;
  s->ctrl_checksum_errors = m->cmd_line.parser.checksum_errors;
  s->disp_checksum_errors = m->disp_line.parser.checksum_errors;
  s->dial_plus_count = m->dial_plus_count;
  s->mode_key_count = m->mode_key_count;
  s->wrong_line_frames = m->wrong_line_frames;
}

static size_t finish(int n, size_t cap) {
  if (n < 0 || cap == 0) return 0;
  if ((size_t)n >= cap) return cap - 1;
  return (size_t)n;
}

static void level_str(uint8_t v, char *out, size_t cap) {
  if (v == 0xFF) snprintf(out, cap, "null");
  else snprintf(out, cap, "%u", (unsigned)v);
}

size_t boiler_snapshot_to_json(const boiler_snapshot_t *s, char *buf, size_t cap) {
  char heat[8], san[8];
  const char *msg = (s->error_active && s->message_on_screen && !s->info_screen) ? boiler_describe_message(s->message_index) : NULL;
  char screen[64], flame[8];
  int n;
  boiler_snapshot_screen_text(s, screen, sizeof screen);
  boiler_snapshot_flame_text(s, flame, sizeof flame);
  level_str(s->heating_level, heat, sizeof heat);
  level_str(s->sanitary_raw, san, sizeof san);
  n = snprintf(buf, cap,
               "{\"uptime_s\":%lu,\"mode\":\"%s\",\"heating_level\":%s,\"sanitary_raw\":%s,"
               "\"display_text\":\"%s\",\"display_blank\":%s,"
               "\"flame\":\"%s\",\"power_led\":%s,\"pressure_screen\":%s,\"screen\":\"%s\",\"info_screen\":%s,"
               "\"temp\":{\"actual\":%d,\"heating_set\":%d,\"sanitary_set\":%d},"
               "\"error\":{\"active\":%s,\"code\":\"%s\",\"info\":\"%s\"},"
               "\"boot\":{\"in_progress\":%s,\"count\":%lu},"
               "\"links\":{\"control\":{\"alive\":%s,\"fps\":%lu.%lu},"
               "\"display\":{\"alive\":%s,\"fps\":%lu.%lu}},"
               "\"keys\":{\"dial_plus\":%lu,\"mode\":%lu},"
               "\"parser\":{\"control_frames\":%lu,\"display_frames\":%lu,"
               "\"control_checksum_errors\":%lu,\"display_checksum_errors\":%lu,"
               "\"wrong_line_frames\":%lu}}",
               (unsigned long)(s->uptime_ms / 1000), boiler_mode_name(s->mode), heat, san,
               s->text, s->blank ? "true" : "false",
               flame, s->power_led ? "true" : "false", s->pressure_screen ? "true" : "false", screen,
               s->info_screen ? "true" : "false",
               (int)s->actual_c, (int)s->heat_set_c, (int)s->san_set_c,
               s->error_active ? "true" : "false", s->error_active ? s->error_code : "",
               s->error_active ? (msg ? msg : boiler_describe_code(s->error_code)) : "",
               s->in_boot ? "true" : "false", (unsigned long)s->boot_count,
               s->ctrl_alive ? "true" : "false", (unsigned long)(s->ctrl_fps_x10 / 10),
               (unsigned long)(s->ctrl_fps_x10 % 10),
               s->disp_alive ? "true" : "false", (unsigned long)(s->disp_fps_x10 / 10),
               (unsigned long)(s->disp_fps_x10 % 10),
               (unsigned long)s->dial_plus_count, (unsigned long)s->mode_key_count,
               (unsigned long)s->ctrl_frames, (unsigned long)s->disp_frames,
               (unsigned long)s->ctrl_checksum_errors, (unsigned long)s->disp_checksum_errors,
               (unsigned long)s->wrong_line_frames);
  return finish(n, cap);
}

size_t boiler_event_to_json(const boiler_event_t *ev, char *buf, size_t cap) {
  const char *name = boiler_event_name(ev->type);
  int n;
  switch (ev->type) {
    case BOILER_EV_MODE_CHANGED:
      n = snprintf(buf, cap, "{\"event\":\"%s\",\"value\":\"%s\"}", name,
                   boiler_mode_name((boiler_mode_t)ev->value));
      break;
    case BOILER_EV_HEATING_LEVEL:
    case BOILER_EV_SANITARY_RAW:
    case BOILER_EV_KEY_UNKNOWN:
      n = snprintf(buf, cap, "{\"event\":\"%s\",\"value\":%u}", name, (unsigned)ev->value);
      break;
    case BOILER_EV_KEY_HEATING:
    case BOILER_EV_KEY_SANITARY:
      n = snprintf(buf, cap, "{\"event\":\"%s\",\"value\":%d}", name, (int)(int8_t)ev->value);
      break;
    case BOILER_EV_ERROR_APPEARED:
    case BOILER_EV_ERROR_CHANGED:
      n = snprintf(buf, cap, "{\"event\":\"%s\",\"code\":\"%s\",\"info\":\"%s\"}", name, ev->text,
                   boiler_describe_code(ev->text));
      break;
    case BOILER_EV_ERROR_CLEARED:
      n = snprintf(buf, cap, "{\"event\":\"%s\",\"code\":\"%s\"}", name, ev->text);
      break;
    case BOILER_EV_LINK_LOST:
    case BOILER_EV_LINK_UP:
      n = snprintf(buf, cap, "{\"event\":\"%s\",\"line\":\"%s\"}", name,
                   ev->value == 0 ? "control" : "display");
      break;
    default:
      n = snprintf(buf, cap, "{\"event\":\"%s\"}", name);
      break;
  }
  return finish(n, cap);
}

size_t boiler_frame_summary(uint8_t line, const boiler_frame_t *f, char *buf, size_t cap) {
  boiler_frame_kind_t kind = boiler_classify(f);
  int n;
  (void)line;

  if (kind == BOILER_FRAME_STATUS) {
    boiler_status_t s;
    boiler_decode_status(f, &s);
    if (s.placeholder) {
      n = snprintf(buf, cap, "STATUS blank");
    } else {
      n = snprintf(buf, cap, "STATUS text='%s' mode=%s heat=%u san=%u", s.text,
                   boiler_mode_name(s.mode), (unsigned)s.heating_level, (unsigned)s.sanitary_raw);
    }
  } else if (kind == BOILER_FRAME_HELLO) {
    n = snprintf(buf, cap, "HELLO (control board power-up)");
  } else if (kind == BOILER_FRAME_KEYS) {
    boiler_keys_t k;
    boiler_decode_keys(f, &k);
    if (k.heating_delta == 0 && k.sanitary_delta == 0 && !k.mode_key && k.unknown_bits == 0) {
      n = snprintf(buf, cap, "KEYS idle");
    } else {
      char h[16] = "", s[16] = "";
      if (k.heating_delta) snprintf(h, sizeof h, " heat%+d", (int)k.heating_delta);
      if (k.sanitary_delta) snprintf(s, sizeof s, " san%+d", (int)k.sanitary_delta);
      n = snprintf(buf, cap, "KEYS%s%s%s%s", h, s, k.mode_key ? " MODE" : "", k.unknown_bits ? " unknown-bits" : "");
    }
  } else {
    n = snprintf(buf, cap, "UNKNOWN len=%u type=0x%02X", (unsigned)f->size, (unsigned)f->data[2]);
  }
  return finish(n, cap);
}
