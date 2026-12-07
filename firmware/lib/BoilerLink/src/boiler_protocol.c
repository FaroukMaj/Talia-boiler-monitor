#include "boiler_protocol.h"

#include <string.h>
#include <strings.h>

uint16_t boiler_checksum16(const uint8_t *f, size_t size) {
  size_t last, i;
  uint16_t sum = 0;
  if (size < 2) return 0;
  last = (size_t)f[1] + 2u; /* index of ETX */
  if (last >= size) return 0;
  for (i = 1; i <= last; i++) sum = (uint16_t)(sum + f[i]);
  return sum;
}

boiler_frame_kind_t boiler_classify(const boiler_frame_t *f) {
  uint8_t type, len;
  if (f->size < 5) return BOILER_FRAME_UNKNOWN;
  type = f->data[2];
  len = f->data[1];
  if (type == BOILER_TYPE_FROM_COMMAND && len == 0x14 && f->size == 25) return BOILER_FRAME_STATUS;
  if (type == BOILER_TYPE_FROM_COMMAND && len == 0x07 && f->size == 12) return BOILER_FRAME_HELLO;
  if (type == BOILER_TYPE_FROM_DISPLAY && len == 0x0F && f->size == 20) return BOILER_FRAME_KEYS;
  return BOILER_FRAME_UNKNOWN;
}

void boiler_parser_init(boiler_parser_t *p) { memset(p, 0, sizeof(*p)); }

static void drop_one(boiler_parser_t *p) {
  if (p->n == 0) return;
  memmove(p->buf, p->buf + 1, (size_t)p->n - 1u);
  p->n--;
}

bool boiler_parser_feed(boiler_parser_t *p, uint8_t b, boiler_frame_t *out) {
  if (p->n >= BOILER_MAX_FRAME) drop_one(p);
  p->buf[p->n++] = b;

  while (p->n > 0) {
    uint8_t len;
    size_t total;
    uint16_t calc, got;

    if (p->buf[0] != BOILER_STX) {
      drop_one(p);
      p->resync_drops++;
      continue;
    }
    if (p->n < 2) return false;

    len = p->buf[1];
    if (len == 0 || len > BOILER_MAX_LEN_BYTE) {
      drop_one(p);
      p->resync_drops++;
      continue;
    }

    total = (size_t)len + 5u;
    if (p->n < total) return false; /* need more bytes */

    calc = boiler_checksum16(p->buf, total);
    got = (uint16_t)(p->buf[len + 3] | ((uint16_t)p->buf[len + 4] << 8));
    if (p->buf[len + 2] == BOILER_ETX && calc == got) {
      memcpy(out->data, p->buf, total);
      out->size = (uint8_t)total;
      memmove(p->buf, p->buf + total, (size_t)p->n - total);
      p->n = (uint8_t)(p->n - total);
      p->frames_ok++;
      return true;
    }

    p->checksum_errors++;
    drop_one(p); /* maybe the STX was payload data; rescan from the next byte */
  }
  return false;
}

size_t boiler_build_frame(uint8_t type, const uint8_t *payload, uint8_t payload_len,
                          uint8_t *out, size_t out_cap) {
  size_t total = (size_t)payload_len + 6u;
  uint16_t c;
  if (total > BOILER_MAX_FRAME || out_cap < total) return 0;
  out[0] = BOILER_STX;
  out[1] = (uint8_t)(payload_len + 1u);
  out[2] = type;
  if (payload_len) memcpy(out + 3, payload, payload_len);
  out[3 + payload_len] = BOILER_ETX;
  c = boiler_checksum16(out, total);
  out[4 + payload_len] = (uint8_t)(c & 0xFFu);
  out[5 + payload_len] = (uint8_t)(c >> 8);
  return total;
}

static bool is_printable(uint8_t c) { return c >= 0x20 && c <= 0x7E; }

bool boiler_decode_status(const boiler_frame_t *f, boiler_status_t *out) {
  uint8_t a, b, c, level;
  if (boiler_classify(f) != BOILER_FRAME_STATUS) return false;

  a = f->data[5];
  b = f->data[6];
  c = f->data[7];
  out->placeholder = (a == 0x01 && b == 0x01 && c == 0x01);
  if (is_printable(a) && is_printable(b) && is_printable(c)) {
    out->text[0] = (char)a;
    out->text[1] = (char)b;
    out->text[2] = (char)c;
    out->text[3] = '\0';
  } else {
    out->text[0] = '\0';
  }

  level = f->data[18];
  out->levels_valid = !out->placeholder;
  out->heating_level = (uint8_t)(level >> 4);
  out->sanitary_raw = (uint8_t)(level & 0x0Fu);
  out->mode_byte = f->data[14];
  out->unknown9 = f->data[9];
  out->unknown13 = f->data[13];
  out->screen_byte = f->data[8];
  out->message_index = f->data[9];
  out->error_screen = !out->placeholder && (f->data[8] & 0x0Fu) != 0;
  out->power_led = (f->data[12] & 0x04u) != 0;
  out->flame_icon = (f->data[15] & 0x01u) != 0;
  out->no_flame_icon = (f->data[15] & 0x02u) != 0;
  out->pressure_screen = (f->data[16] & 0x08u) != 0;
  /* Bytes 19..21 carry rotating data channels on the real boiler, so byte 20 is NOT the flame bar count
   * there (it was on the bench). Only the flame icon (byte 15 bit 0) is trusted. */
  out->flame_level = 0;
  out->chan1_bars = (f->data[19] == 0x01) ? (int16_t)(f->data[20] & 0x07u) : -1; /* measured 2026-11-22: 1 idle, 2..3 flame */
  out->temp_marker = f->data[4];
  out->channel = f->data[19];
  out->chan8_c = (f->data[19] == 0x08 && f->data[21] >= 20 && f->data[21] <= 99) ? (int16_t)f->data[21] : -1;
  out->error_flag = (f->data[11] & 0xC0u) == 0xC0u;
  out->info_screen = (f->data[13] & 0x80u) != 0;
  out->c_icon = (f->data[16] & 0x10u) != 0;
  out->temp_for = (f->data[4] == 'd') ? 2 : 0; /* sanitary setpoint marker; heating setpoints are told apart in the monitor */
  out->temp_c = -1;
  if (out->c_icon && !out->placeholder) {
    int i, digits = 0, val = 0;
    bool ok = true;
    for (i = 5; i <= 7; i++) {
      uint8_t ch = f->data[i];
      if (ch >= '0' && ch <= '9') { val = val * 10 + (ch - '0'); digits++; }
      else if (ch != ' ') ok = false;
    }
    if (ok && digits > 0) out->temp_c = (int16_t)val;
  }

  if (out->placeholder || (a == ' ' && b == ' ' && c == ' ' && f->data[14] == 0x00)) {
    /* 01 01 01 (bench) or, on the real board, blank text with the mode byte at 00: off. The monitor turns the
     * placeholder case into BOOT during start-up. */
    out->mode = BOILER_MODE_OFF;
  } else {
    /* bit 0x20 of byte 14 is an extra flag (seen as E6/E2 after the panel keys were used,
     * byte 13 also gains 0x20): it does not change the mode, so mask it out */
    switch (out->mode_byte & 0xDFu) {
      case 0xC6: out->mode = BOILER_MODE_WINTER; break;
      case 0xC2: out->mode = BOILER_MODE_SUMMER; break;
      case 0x80: out->mode = BOILER_MODE_ANTIFREEZE; break;
      default:   out->mode = BOILER_MODE_UNKNOWN; break;
    }
  }
  return true;
}

bool boiler_decode_keys(const boiler_frame_t *f, boiler_keys_t *out) {
  uint8_t other = 0;
  int i;
  if (boiler_classify(f) != BOILER_FRAME_KEYS) return false;

  out->heating_delta = (int8_t)f->data[5];
  out->sanitary_delta = (int8_t)f->data[4];
  out->dial_plus = out->heating_delta > 0;
  out->mode_key = (f->data[7] & 0x04u) != 0;
  out->onoff_key = (f->data[6] & 0x01u) != 0;

  /* Only the two key bytes count. On the real board the other bytes (3 = address, 8..12, 14 = channel counter)
   * hold constants or counters, so they are not key bits. Known bits: byte 6 = ON/OFF 01, reset 02, menu 10, esc 20;
   * byte 7 = info 02, mode 04. A new button shows up in unknown_bits. */
  (void)i;
  other = (uint8_t)((f->data[6] & (uint8_t)~0x33u) | (f->data[7] & (uint8_t)~0x06u));
  out->unknown_bits = other;
  return true;
}

const char *boiler_mode_name(boiler_mode_t m) {
  switch (m) {
    case BOILER_MODE_WINTER:     return "winter";
    case BOILER_MODE_SUMMER:     return "summer";
    case BOILER_MODE_ANTIFREEZE: return "antifreeze";
    case BOILER_MODE_OFF:        return "off";
    case BOILER_MODE_BOOT:       return "boot";
    default:                     return "unknown";
  }
}

/* ---- key table. Fill in index/mask (and verified) as keys are found. ----- */
static const boiler_key_def_t k_keys[BOILER_KEY_COUNT] = {
    {"mode", 7, 0x04, true, 2},
    {"heating+", 5, 0x01, true, 1},  /* byte 5 = signed step: 0x01 = +1 */
    {"heating-", 5, 0xFF, true, 1},  /* 0xFF = -1 */
    {"sanitary+", 4, 0x01, true, 1}, /* byte 4 = signed step: 0x01 = +1 */
    {"sanitary-", 4, 0xFF, true, 1}, /* 0xFF = -1 */
    {"onoff", 6, 0x01, false, 2},
    {"reset", 6, 0x02, false, 2},
    {"menu", 6, 0x10, false, 2},
    {"esc", 6, 0x20, false, 2},
    {"info", 7, 0x02, false, 2},
};

const boiler_key_def_t *boiler_key_def(boiler_key_t k) {
  return ((unsigned)k < BOILER_KEY_COUNT) ? &k_keys[k] : NULL;
}

static bool name_is(const char *s, const char *const *list) {
  for (; *list; list++)
    if (strcasecmp(s, *list) == 0) return true;
  return false;
}

bool boiler_key_parse(const char *name, boiler_key_t *out) {
  static const char *const mode[] = {"mode", "m", NULL};
  static const char *const hup[] = {"heating+", "heat+", "h+", "heating_up", NULL};
  static const char *const hdn[] = {"heating-", "heat-", "h-", "heating_down", NULL};
  static const char *const sup[] = {"sanitary+", "sanitaire+", "san+", "s+", "sanitary_up", NULL};
  static const char *const sdn[] = {"sanitary-", "sanitaire-", "san-", "s-", "sanitary_down", NULL};
  static const char *const onoff[] = {"onoff", "power", NULL};
  static const char *const reset[] = {"reset", NULL};
  static const char *const menu[] = {"menu", "ok", NULL};
  static const char *const esc[] = {"esc", NULL};
  static const char *const info[] = {"info", NULL};
  if (!name || !out) return false;
  if (name_is(name, onoff)) *out = BOILER_KEY_ONOFF;
  else if (name_is(name, reset)) *out = BOILER_KEY_RESET;
  else if (name_is(name, menu)) *out = BOILER_KEY_MENU_OK;
  else if (name_is(name, esc)) *out = BOILER_KEY_ESC;
  else if (name_is(name, info)) *out = BOILER_KEY_INFO;
  else if (name_is(name, mode)) *out = BOILER_KEY_MODE;
  else if (name_is(name, hup)) *out = BOILER_KEY_HEAT_UP;
  else if (name_is(name, hdn)) *out = BOILER_KEY_HEAT_DOWN;
  else if (name_is(name, sup)) *out = BOILER_KEY_SAN_UP;
  else if (name_is(name, sdn)) *out = BOILER_KEY_SAN_DOWN;
  else return false;
  return true;
}
