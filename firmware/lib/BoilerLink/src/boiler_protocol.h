/*
 * BoilerLink - decoder for the display <-> command-board UART of a
 * Chaffoteaux boiler (observed on a Talia Green, 9600 8N1).
 *
 * Plain C, no Arduino dependency.
 *
 * Frame layout (multi-byte values little endian):
 *
 *   [0]         STX  0x02
 *   [1]         L    length byte, total frame size = L + 5
 *   [2]         type 0x50 = sent by command board, 0x51 = sent by display
 *   [3 .. L+1]  payload
 *   [L+2]       ETX  0x03
 *   [L+3..L+4]  checksum16 = sum of bytes [1 .. L+2], low byte first
 *
 * Known frames (see docs/protocol.md for the evidence behind every field):
 *   HELLO  12 bytes  command board, once at power-up
 *   STATUS 25 bytes  command board -> display (text, levels, mode)
 *   KEYS   20 bytes  display -> command board (dial +, Mode)
 */
#ifndef BOILER_PROTOCOL_H
#define BOILER_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOILER_STX 0x02u
#define BOILER_ETX 0x03u
#define BOILER_MAX_LEN_BYTE 48u
#define BOILER_MAX_FRAME (BOILER_MAX_LEN_BYTE + 5u)

#define BOILER_TYPE_FROM_COMMAND 0x50u
#define BOILER_TYPE_FROM_DISPLAY 0x51u

typedef enum {
  BOILER_FRAME_UNKNOWN = 0,
  BOILER_FRAME_HELLO,
  BOILER_FRAME_STATUS,
  BOILER_FRAME_KEYS
} boiler_frame_kind_t;

typedef struct {
  uint8_t data[BOILER_MAX_FRAME];
  uint8_t size;
} boiler_frame_t;

/* Byte-at-a-time frame extractor with resynchronisation. */
typedef struct {
  uint8_t buf[BOILER_MAX_FRAME];
  uint8_t n;
  uint32_t frames_ok;
  uint32_t checksum_errors;
  uint32_t resync_drops;
} boiler_parser_t;

void boiler_parser_init(boiler_parser_t *p);

/* Feed one received byte. Returns true when `out` holds a complete,
 * checksum-valid frame. */
bool boiler_parser_feed(boiler_parser_t *p, uint8_t b, boiler_frame_t *out);

/* Sum of bytes [1 .. L+2] of a complete frame buffer. */
uint16_t boiler_checksum16(const uint8_t *frame, size_t size);

boiler_frame_kind_t boiler_classify(const boiler_frame_t *f);

/* Builds a valid frame (STX, L, type, payload, ETX, checksum) into `out`.
 * Returns the frame size, or 0 if it does not fit. Used by tests; the
 * bridge only changes frames when a key press or a debug command asks for it. */
size_t boiler_build_frame(uint8_t type, const uint8_t *payload, uint8_t payload_len,
                          uint8_t *out, size_t out_cap);

/* ---- STATUS frame (command board -> display) ---------------------------- */

typedef enum {
  BOILER_MODE_UNKNOWN = 0,
  BOILER_MODE_WINTER,     /* mode byte 0xC6 */
  BOILER_MODE_SUMMER,     /* mode byte 0xC2 */
  BOILER_MODE_ANTIFREEZE, /* mode byte 0x80 */
  BOILER_MODE_OFF,        /* blank display (01 01 01), not in boot */
  BOILER_MODE_BOOT        /* blank display during start-up (set by the monitor) */
} boiler_mode_t;

typedef struct {
  char text[4];         /* 3 ASCII chars on the display ("110", "Err", "201"), or "" */
  bool placeholder;     /* text bytes are 01 01 01: blank display (boot or off) */
  bool levels_valid;    /* level byte is meaningful (not a placeholder frame) */
  uint8_t heating_level;/* high digit of byte 18 (1..7 seen, 0 in summer/antifreeze) */
  uint8_t sanitary_raw; /* low digit of byte 18 (display 6/6 read as 6 in winter/summer) */
  uint8_t mode_byte;    /* byte 14 */
  boiler_mode_t mode;   /* decoded from mode_byte / placeholder */
  uint8_t unknown9;     /* byte 9 (same value as message_index) */
  uint8_t unknown13;    /* byte 13: bit 0x10 toggles with the Err/code blink */

  /* Display "picture" bits, found by bench probing (docs/display_messages.md) */
  uint8_t screen_byte;    /* byte 8: low nibble set = dotted area shows the byte-9 message, 0x00 = "EASY OFF" screen,
                           * high nibble only = "Service Name" screen */
  uint8_t message_index;  /* byte 9: number in the display's error-message list (boiler_describe_message) */
  bool error_screen;      /* byte 8 low nibble set and the display not blank: message_index is on screen */
  bool power_led;         /* byte 12 bit 0x04: power LED on */
  bool flame_icon;        /* byte 15 bit 0x01: flame icon. Confirmed on a real boiler */
  bool no_flame_icon;     /* byte 15 bit 0x02: the "no flame" cross. Bench only */
  bool pressure_screen;   /* byte 16 bit 0x08: ".0 bar" pressure screen */

  /* Found on the bench (docs/display_messages.md) */
  uint8_t flame_level;    /* always 0: byte 20 is a data channel on a real boiler, see chan1_bars */
  bool error_flag;        /* byte 11 bits 0x40 AND 0x80: error active (repair icon + error code); clearing either bit = idle */
  bool c_icon;            /* byte 16 bit 0x10: the "c" (degrees C) icon next to the 7-segment digits */
  int16_t temp_c;         /* digits of bytes 5..7 as a number when c_icon is on and they are digits/spaces, else -1.
                           * temp_marker says whether it is the boiler temperature or a setpoint */
  uint8_t temp_for;       /* 2 = sanitary setpoint (marker d), else 0; the monitor tells heating setpoints apart */
  bool info_screen;       /* byte 13 bit 0x80: the "i" icon, the dotted area shows the info list (byte 9 = 0x41..0x7A) */

  /* Measured on a real, running boiler */
  uint8_t temp_marker;    /* byte 4: 'c' (0x63) idle = actual boiler temperature, 'C' (0x43) = actual temperature while the
                           * boiler heats OR the selected heating setpoint for ~5 s after a heating dial click,
                           * 'd' (0x64) = selected sanitary setpoint for a few seconds after a sanitary dial click, 0x20 = blank */
  uint8_t channel;        /* byte 19: rotating data channel (1,2,3,4,8); bytes 20/21 carry that channel's value */
  int16_t chan1_bars;     /* channel 1, byte 20: flame bars (01 idle/1 bar, 02, 03 seen while the flame is lit), else -1 */
  int16_t chan8_c;       /* channel 8, byte 21: the selected SANITARY setpoint in deg C (0x24 = 36 ... 0x28 = 40), else -1 */
} boiler_status_t;

bool boiler_decode_status(const boiler_frame_t *f, boiler_status_t *out);

/* ---- KEYS frame (display -> command board) ------------------------------ */

typedef struct {
  int8_t heating_delta;   /* byte 5: signed dial steps since the last frame (+1 = up, 0xFF = -1 ...) */
  int8_t sanitary_delta;  /* byte 4: same for the sanitary dial */
  bool dial_plus;         /* heating_delta > 0 */
  bool mode_key;          /* byte 7 bit 2 (0x04) */
  bool onoff_key;         /* byte 6 bit 0 (0x01): ON/OFF key (a short press of ~0.25 s toggles both ways) */
  uint8_t unknown_bits;   /* OR of every other non-constant payload bit (byte 7 bits 02/80, byte 14 bit 08 ... seen, unmapped) */
} boiler_keys_t;

bool boiler_decode_keys(const boiler_frame_t *f, boiler_keys_t *out);

const char *boiler_mode_name(boiler_mode_t m);

/* ---- Keys the bridge can press for you (display -> command board) -------- *
 * A key is "bit `mask` set in byte `index` of the display's KEYS frame".
 * mask 0 = bit not found yet (the key cannot be pressed). verified = seen on
 * the real display AND confirmed by the command board's reaction. */
typedef enum {
  BOILER_KEY_MODE = 0,
  BOILER_KEY_HEAT_UP,
  BOILER_KEY_HEAT_DOWN,
  BOILER_KEY_SAN_UP,
  BOILER_KEY_SAN_DOWN,
  /* The five above are the everyday keys (allowed on the MQTT Rx topic). The rest were
   * read from the real display; verified = false until their injection is confirmed. */
  BOILER_KEY_ONOFF,
  BOILER_KEY_RESET,
  BOILER_KEY_MENU_OK,
  BOILER_KEY_ESC,
  BOILER_KEY_INFO,
  BOILER_KEY_COUNT
} boiler_key_t;

typedef struct {
  const char *name; /* "mode", "heating+", ... */
  uint8_t index;    /* byte index in the 20-byte KEYS frame */
  uint8_t mask;     /* value OR-ed into that byte while pressed; 0 = unknown. For the dials the
                     * byte is a signed step count: 0x01 = +1, 0xFF = -1 */
  bool verified;
  uint8_t hold;     /* frames the value is sent for one press (a dial click = 1 frame, Mode = 2) */
} boiler_key_def_t;

const boiler_key_def_t *boiler_key_def(boiler_key_t k);
/* Accepts mode|m, heating+|heat+|h+, heating-|heat-|h-, sanitary+|sanitaire+|san+|s+, ... (case-insensitive). */
bool boiler_key_parse(const char *name, boiler_key_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BOILER_PROTOCOL_H */
