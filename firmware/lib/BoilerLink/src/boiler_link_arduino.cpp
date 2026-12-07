// Arduino glue for boiler_link: Serial (the programming/USB port) is the
// debug console. Kept out of boiler_link.c so the C library stays free of
// Arduino dependencies.
#include <Arduino.h>

#include "boiler_link.h"

static void dbg_write(const char *data, size_t len) { Serial.write(reinterpret_cast<const uint8_t *>(data), len); }

static int dbg_read(void) { return Serial.available() ? Serial.read() : -1; }

extern "C" bool boiler_link_begin_arduino(void) {
  boiler_link_config_t cfg;
  Serial.begin(BOILER_CONSOLE_BAUD);
  boiler_link_config_defaults(&cfg);
  cfg.write = dbg_write;
  cfg.read = dbg_read;
  return boiler_link_begin(&cfg);
}
