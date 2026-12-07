#include "boiler_monitor.h"

#include <stdio.h>
#include <string.h>

void boiler_config_defaults(boiler_config_t *cfg) {
  cfg->link_timeout_ms = 2000;
  cfg->boot_grace_ms = 8000; /* measured: boot messages (Err, 201) end 7.2-7.6 s after HELLO */
  cfg->error_window_ms = 6000;
}

void boiler_monitor_init(boiler_monitor_t *m, const boiler_config_t *cfg) {
  memset(m, 0, sizeof(*m));
  if (cfg) m->cfg = *cfg; else boiler_config_defaults(&m->cfg);
  boiler_parser_init(&m->cmd_line.parser);
  boiler_parser_init(&m->disp_line.parser);
  m->mode = BOILER_MODE_UNKNOWN;
  m->heating_level = 0xFF;
  m->sanitary_raw = 0xFF;
  m->actual_c = -1;
  m->heat_set_c = -1;
  m->san_set_c = -1;
}

void boiler_monitor_note_heating_click(boiler_monitor_t *m, uint32_t now_ms) {
  m->heat_key_seen = true;
  m->last_heat_key_ms = now_ms;
}

#define SETPOINT_WINDOW_MS 5500u /* the display shows the setpoint until ~5 s after the last click (measured 3.5-5.3 s) */

/* Temperature text of the 7-segment area, told apart by the marker in byte 4 (see boiler_status_t) */
static void update_temps(boiler_monitor_t *m, const boiler_status_t *s, uint32_t now_ms) {
  if (s->mode == BOILER_MODE_OFF || s->placeholder) {
    m->actual_c = -1;
    return;
  }
  if (s->chan8_c >= 0) m->san_set_c = s->chan8_c;
  if (s->temp_c < 0) return;
  if (s->temp_marker == 'd') {
    m->san_set_c = s->temp_c;
  } else if (s->temp_marker == 'C' && m->heat_key_seen && (uint32_t)(now_ms - m->last_heat_key_ms) < SETPOINT_WINDOW_MS) {
    m->heat_set_c = s->temp_c;
  } else if (s->temp_marker == 'c' || s->temp_marker == 'C') {
    m->actual_c = s->temp_c;
  }
}

void boiler_monitor_set_event_callback(boiler_monitor_t *m, boiler_event_cb_t cb, void *user) {
  m->event_cb = cb;
  m->event_user = user;
}

void boiler_monitor_set_frame_callback(boiler_monitor_t *m, boiler_frame_cb_t cb, void *user) {
  m->frame_cb = cb;
  m->frame_user = user;
}

static void emit(boiler_monitor_t *m, boiler_event_type_t type, uint32_t now_ms,
                 const char *text, uint8_t value) {
  boiler_event_t ev;
  if (!m->event_cb) return;
  ev.type = type;
  ev.time_ms = now_ms;
  ev.value = value;
  ev.text[0] = '\0';
  if (text) {
    strncpy(ev.text, text, 3);
    ev.text[3] = '\0';
  }
  m->event_cb(&ev, m->event_user);
}

/* ---- boot window --------------------------------------------------------- */

static void update_boot_window(boiler_monitor_t *m, uint32_t now_ms) {
  if (m->in_boot && (uint32_t)(now_ms - m->boot_start_ms) >= m->cfg.boot_grace_ms) {
    m->in_boot = false;
  }
}

/* ---- error logic ---------------------------------------------------------
 * The display alternates "Err" and the code (about 2 s each). An error is
 * active while both have been seen recently, outside the boot window. While
 * the display is blank (off) the state is frozen. */
static void evaluate_error(boiler_monitor_t *m, uint32_t now_ms) {
  bool active;
  if (m->status_valid && m->status.placeholder && !m->in_boot) return; /* frozen while off */
  if (m->cmd_line.seen && !m->cmd_line.alive) return; /* frozen while the line is down: unknown, not "cleared" */

  active = m->err_text_seen && m->code_seen &&
           (uint32_t)(now_ms - m->last_err_text_ms) <= m->cfg.error_window_ms &&
           (uint32_t)(now_ms - m->last_code_ms) <= m->cfg.error_window_ms;

  if (active && !m->error_active) {
    strncpy(m->error_code, m->last_code, 4);
    m->error_active = true;
    emit(m, BOILER_EV_ERROR_APPEARED, now_ms, m->error_code, 0);
  } else if (active && m->error_active && strncmp(m->error_code, m->last_code, 3) != 0) {
    strncpy(m->error_code, m->last_code, 4);
    emit(m, BOILER_EV_ERROR_CHANGED, now_ms, m->error_code, 0);
  } else if (!active && m->error_active) {
    m->error_active = false;
    emit(m, BOILER_EV_ERROR_CLEARED, now_ms, m->error_code, 0);
    m->error_code[0] = '\0';
  }
}

/* ---- frame handlers ------------------------------------------------------ */

static void handle_hello(boiler_monitor_t *m, uint32_t now_ms) {
  m->in_boot = true;
  m->boot_start_ms = now_ms;
  m->boot_count++;
  m->err_text_seen = false;
  m->code_seen = false;
  if (m->error_active) {
    m->error_active = false;
    emit(m, BOILER_EV_ERROR_CLEARED, now_ms, m->error_code, 0);
    m->error_code[0] = '\0';
  }
  emit(m, BOILER_EV_BOOT, now_ms, NULL, 0);
}

static void handle_status(boiler_monitor_t *m, const boiler_frame_t *f, uint32_t now_ms) {
  boiler_status_t s;
  boiler_mode_t new_mode;

  if (!boiler_decode_status(f, &s)) return;
  m->status = s;
  m->status_valid = true;
  update_boot_window(m, now_ms);
  update_temps(m, &s, now_ms);
  if (s.chan1_bars >= 0) m->flame_bars = (uint8_t)(s.chan1_bars > 6 ? 6 : s.chan1_bars);

  new_mode = s.mode;
  if (s.placeholder && m->in_boot) new_mode = BOILER_MODE_BOOT;
  if (new_mode != m->mode) {
    m->mode = new_mode;
    emit(m, BOILER_EV_MODE_CHANGED, now_ms, NULL, (uint8_t)new_mode);
  }

  if (s.levels_valid) {
    if (s.heating_level != m->heating_level) {
      m->heating_level = s.heating_level;
      emit(m, BOILER_EV_HEATING_LEVEL, now_ms, NULL, s.heating_level);
    }
    if (s.sanitary_raw != m->sanitary_raw) {
      m->sanitary_raw = s.sanitary_raw;
      emit(m, BOILER_EV_SANITARY_RAW, now_ms, NULL, s.sanitary_raw);
    }
  }

  if (!s.placeholder && !m->in_boot && s.text[0] != '\0') {
    if (strncmp(s.text, "Err", 3) == 0) {
      m->last_err_text_ms = now_ms;
      m->err_text_seen = true;
    } else {
      strncpy(m->last_code, s.text, 4);
      m->last_code_ms = now_ms;
      m->code_seen = true;
    }
  }
  evaluate_error(m, now_ms);
}

static void handle_keys(boiler_monitor_t *m, const boiler_frame_t *f, uint32_t now_ms) {
  boiler_keys_t k;
  if (!boiler_decode_keys(f, &k)) return;

  if (k.dial_plus && !m->prev_dial) {
    m->dial_plus_count++;
    emit(m, BOILER_EV_KEY_DIAL_PLUS, now_ms, NULL, 0);
  }
  if (k.heating_delta != 0) {
    m->heat_key_seen = true;
    m->last_heat_key_ms = now_ms;
    emit(m, BOILER_EV_KEY_HEATING, now_ms, NULL, (uint8_t)k.heating_delta);
  }
  if (k.sanitary_delta != 0) emit(m, BOILER_EV_KEY_SANITARY, now_ms, NULL, (uint8_t)k.sanitary_delta);
  if (k.mode_key && !m->prev_mode_key) {
    m->mode_key_count++;
    emit(m, BOILER_EV_KEY_MODE, now_ms, NULL, 0);
  }
  if (k.unknown_bits != 0 && k.unknown_bits != m->prev_unknown_bits) {
    emit(m, BOILER_EV_KEY_UNKNOWN, now_ms, NULL, k.unknown_bits);
  }
  m->prev_dial = k.dial_plus;
  m->prev_mode_key = k.mode_key;
  m->prev_unknown_bits = k.unknown_bits;
}

static void line_frame(boiler_monitor_t *m, boiler_line_t *line, uint8_t line_id,
                       const boiler_frame_t *f, uint32_t now_ms) {
  boiler_frame_kind_t kind = boiler_classify(f);

  line->seen = true;
  line->last_frame_ms = now_ms;
  line->frames++;
  line->win_frames++;
  if (!line->alive) {
    line->alive = true;
    emit(m, BOILER_EV_LINK_UP, now_ms, NULL, line_id);
  }
  if (m->frame_cb) m->frame_cb(line_id, f, now_ms, m->frame_user);

  /* Frame kinds are recognised wherever they arrive; count the ones that
   * belong on the other line so a swapped wiring is easy to spot. */
  if ((line_id == 0 && kind == BOILER_FRAME_KEYS) ||
      (line_id == 1 && (kind == BOILER_FRAME_STATUS || kind == BOILER_FRAME_HELLO))) {
    m->wrong_line_frames++;
  }

  switch (kind) {
    case BOILER_FRAME_HELLO:  handle_hello(m, now_ms); break;
    case BOILER_FRAME_STATUS: handle_status(m, f, now_ms); break;
    case BOILER_FRAME_KEYS:   handle_keys(m, f, now_ms); break;
    default: break;
  }
}

static void feed(boiler_monitor_t *m, boiler_line_t *line, uint8_t line_id,
                 uint8_t byte, uint32_t now_ms) {
  boiler_frame_t f;
  if (boiler_parser_feed(&line->parser, byte, &f)) line_frame(m, line, line_id, &f, now_ms);
}

void boiler_monitor_feed_command_line(boiler_monitor_t *m, uint8_t byte, uint32_t now_ms) {
  feed(m, &m->cmd_line, 0, byte, now_ms);
}

void boiler_monitor_feed_display_line(boiler_monitor_t *m, uint8_t byte, uint32_t now_ms) {
  feed(m, &m->disp_line, 1, byte, now_ms);
}

static void update_line(boiler_monitor_t *m, boiler_line_t *line, uint8_t line_id, uint32_t now_ms) {
  uint32_t win = (uint32_t)(now_ms - line->win_start_ms);
  if (win >= 1000) {
    line->fps_x10 = (line->win_frames * 10000u) / win;
    line->win_frames = 0;
    line->win_start_ms = now_ms;
  }
  if (line->alive && (uint32_t)(now_ms - line->last_frame_ms) > m->cfg.link_timeout_ms) {
    line->alive = false;
    line->fps_x10 = 0;
    emit(m, BOILER_EV_LINK_LOST, now_ms, NULL, line_id);
  }
}

void boiler_monitor_update(boiler_monitor_t *m, uint32_t now_ms) {
  update_boot_window(m, now_ms);
  update_line(m, &m->cmd_line, 0, now_ms);
  update_line(m, &m->disp_line, 1, now_ms);
  evaluate_error(m, now_ms);
}

const char *boiler_event_name(boiler_event_type_t t) {
  switch (t) {
    case BOILER_EV_BOOT:           return "boot";
    case BOILER_EV_MODE_CHANGED:   return "mode";
    case BOILER_EV_HEATING_LEVEL:  return "heating_level";
    case BOILER_EV_SANITARY_RAW:   return "sanitary_raw";
    case BOILER_EV_ERROR_APPEARED: return "error_appeared";
    case BOILER_EV_ERROR_CHANGED:  return "error_changed";
    case BOILER_EV_ERROR_CLEARED:  return "error_cleared";
    case BOILER_EV_KEY_DIAL_PLUS:  return "key_dial_plus";
    case BOILER_EV_KEY_MODE:       return "key_mode";
    case BOILER_EV_KEY_UNKNOWN:    return "key_unknown";
    case BOILER_EV_KEY_HEATING:    return "key_heating";
    case BOILER_EV_KEY_SANITARY:   return "key_sanitary";
    case BOILER_EV_LINK_LOST:      return "link_lost";
    case BOILER_EV_LINK_UP:        return "link_up";
    default:                       return "?";
  }
}

const char *boiler_describe_code(const char *code) {
  if (strncmp(code, "110", 3) == 0) {
    return "UNVERIFIED for Talia Green; on another Chaffoteaux model (Mira C Green) 110 = main heat-exchanger outlet sensor fault";
  }
  if (strncmp(code, "201", 3) == 0) {
    return "shown at every power-up after Err, before the real code (boot message, meaning unknown)";
  }
  return "unknown code";
}

/* Dotted-area message selected by byte 9 of the status frame (the display's error list).
 * Measured on the bench, see docs/display_messages.md.
 * 0x09 and 0x18 are not named yet (NULL); 0x80 and above give the display's own 'TEXT ERROR 67'. */
static const char *const k_messages[0x41] = {
    /* 00 */ "Overheat",
    /* 01 */ "Pressure sens error",
    /* 02 */ "Flow check failed",
    /* 03 */ "Flow Check failed",
    /* 04 */ "Flow check failed",
    /* 05 */ "Flow Check failed",
    /* 06 */ "Flow Check failed",
    /* 07 */ "Filling Needed",
    /* 08 */ "Push filling key",
    /* 09 */ NULL,
    /* 0A */ "Snd Probe Damaged",
    /* 0B */ "Return Probe damaged",
    /* 0C */ "Outdoor sensor Damaged",
    /* 0D */ "Floor stat open circuit",
    /* 0E */ "Primary probe test failed",
    /* 0F */ "Flow check failed",
    /* 10 */ "Flow check failed",
    /* 11 */ "Flow check failed",
    /* 12 */ "Filling needed",
    /* 13 */ "Push filling key",
    /* 14 */ "Filling not completed",
    /* 15 */ "Filling not completed",
    /* 16 */ "Too many filling attempts",
    /* 17 */ "Too many filling attempts",
    /* 18 */ NULL,
    /* 19 */ "Storage lower probe damaged",
    /* 1A */ "Tank probe damaged",
    /* 1B */ "Solar collector probe damaged",
    /* 1C */ "DHW in probe open circuit",
    /* 1D */ "Solar coll max temp",
    /* 1E */ "Solar Coll Frost Prot",
    /* 1F */ "Tank overheat",
    /* 20 */ "Display EEPR err",
    /* 21 */ "PCB fault",
    /* 22 */ "Too many resets",
    /* 23 */ "PCB fault",
    /* 24 */ "PCB fault",
    /* 25 */ "PCB fault",
    /* 26 */ "Mdm-Bus Com err",
    /* 27 */ "GPRS mdm error",
    /* 28 */ "Sim card error",
    /* 29 */ "Mdm-PCB Com err",
    /* 2A */ "Mdm in1 error",
    /* 2B */ "Mdm In2 error",
    /* 2C */ "Room sensor open circuit",
    /* 2D */ "No flame detected",
    /* 2E */ "Flame sensed with gas valve closed",
    /* 2F */ "Flame lift",
    /* 30 */ "1st Ignit Failed",
    /* 31 */ "2nd Ignit Failed",
    /* 32 */ "Flame lift",
    /* 33 */ "Flame lift",
    /* 34 */ "Fumes overflow",
    /* 35 */ "Fumes overflow",
    /* 36 */ "Low fan speed",
    /* 37 */ "Flue sensor open circuit",
    /* 38 */ "APS or FAN off",
    /* 39 */ "APS or FAN off",
    /* 3A */ "Flue overheat",
    /* 3B */ "Exchanger probe open circuit",
    /* 3C */ "Fan error",
    /* 3D */ "APS late closing",
    /* 3E */ "APS close-open",
    /* 3F */ "Low fan speed",
    /* 40 */ "Flue overheat",
};

const char *boiler_describe_message(uint8_t index) {
  return index < sizeof k_messages / sizeof k_messages[0] ? k_messages[index] : NULL;
}

/* Info list ("i" key), byte 9 = 0x41..0x7A. Read off the display set to French;
 * spelling normalised, gaps were blank on screen. */
#define INFO_FIRST 0x41
static const char *const k_info[0x7B - INFO_FIRST] = {
    [0x41 - INFO_FIRST] = "etat pressostat air",
    [0x42 - INFO_FIRST] = "sonde retour z2 defectueuse",
    [0x43 - INFO_FIRST] = "sonde depart z3 defectueuse",
    [0x44 - INFO_FIRST] = "temp chaudiere",
    [0x45 - INFO_FIRST] = "t select chge",
    [0x46 - INFO_FIRST] = "t mesur chge",
    [0x47 - INFO_FIRST] = "t retour chge",
    [0x48 - INFO_FIRST] = "t mesur san",
    [0x49 - INFO_FIRST] = "t fumee",
    [0x4A - INFO_FIRST] = "solaire & accu",
    [0x4B - INFO_FIRST] = "temp accumul",
    [0x4C - INFO_FIRST] = "temp collecteur solaire",
    [0x4D - INFO_FIRST] = "temp ent solaire",
    [0x4E - INFO_FIRST] = "sonde ballon basse",
    [0x4F - INFO_FIRST] = "programme temp accumulateur",
    [0x50 - INFO_FIRST] = "temporis pompe solaire",
    [0x52 - INFO_FIRST] = "service",
    [0x53 - INFO_FIRST] = "mois prochain maintenance",
    [0x54 - INFO_FIRST] = "information maintien",
    [0x55 - INFO_FIRST] = "effacer avis entretien",
    [0x56 - INFO_FIRST] = "reinit ok = oui esc = non",
    [0x57 - INFO_FIRST] = "status entartrage sanit",
    [0x5E - INFO_FIRST] = "statistiques",
    [0x5F - INFO_FIRST] = "heure bruleur on chrg",
    [0x60 - INFO_FIRST] = "heure bruleur on san",
    [0x68 - INFO_FIRST] = "active",
    [0x72 - INFO_FIRST] = "info",
    [0x73 - INFO_FIRST] = "zone n",
    [0x75 - INFO_FIRST] = "pression circuit chauffage",
    [0x76 - INFO_FIRST] = "temp exterieur",
    [0x77 - INFO_FIRST] = "temp interieur",
    [0x78 - INFO_FIRST] = "debit eau sanitaire litres/min",
    [0x79 - INFO_FIRST] = "temp selectionnee chauffage",
    [0x7A - INFO_FIRST] = "temp selectionnee sanitaire",
};

const char *boiler_describe_info(uint8_t index) {
  return (index >= INFO_FIRST && index < 0x7B) ? k_info[index - INFO_FIRST] : NULL;
}

size_t boiler_snapshot_screen_text(const boiler_snapshot_t *s, char *out, size_t cap) {
  const char *t = NULL;
  const char *kind = "";
  int n;
  if (cap == 0) return 0;
  if (s->blank) {
    n = snprintf(out, cap, "none");
  } else {
    if (s->info_screen) {
      t = boiler_describe_info(s->message_index);
      kind = "info: ";
    } else if (s->message_on_screen && s->error_flag) {
      t = boiler_describe_message(s->message_index);
      kind = "error: ";
    }
    if (t) n = snprintf(out, cap, "%s%s", kind, t);
    else if (s->info_screen || (s->message_on_screen && s->error_flag))
      n = snprintf(out, cap, "%s0x%02X", s->info_screen ? "info: " : "error: ", (unsigned)s->message_index);
    else if (!s->message_on_screen && s->mode != BOILER_MODE_OFF && s->mode != BOILER_MODE_BOOT) {
      /* Real boiler, byte 8 = 00: byte 9 is the operating state the dotted area names:
       * 01 = "chauffage" (heating demand), 02 = idle, 04 = "sanitaire" (hot water),
       * 12 = off, 13/14/1E = start-up. Other values are reported as numbers. */
      if (s->message_index == 0x01) n = snprintf(out, cap, "state: chauffage");
      else if (s->message_index == 0x02)
        /* in winter mode the display shows "Post Circ Chge" while idle; no text reported in other modes */
        n = snprintf(out, cap, s->mode == BOILER_MODE_WINTER ? "state: Post Circ Chge" : "none");
      else if (s->message_index == 0x04) n = snprintf(out, cap, "state: sanitaire");
      else n = snprintf(out, cap, "state: 0x%02X", (unsigned)s->message_index);
    } else n = snprintf(out, cap, "none");
  }
  if (n < 0) { out[0] = '\0'; return 0; }
  return (size_t)n >= cap ? cap - 1 : (size_t)n;
}

const char *boiler_snapshot_flame_text(const boiler_snapshot_t *s, char *out, size_t cap) {
  if (!s->flame_icon || s->no_flame_icon) snprintf(out, cap, "off");
  else if (s->flame_level) snprintf(out, cap, "%u", (unsigned)s->flame_level);
  else snprintf(out, cap, "on");
  return out;
}
