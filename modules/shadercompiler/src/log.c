/*

Replaces vkd3d-common/debug.c, which logs to stderr. Mistakes in a shader are in the messages of the compile.

LGPL-2.1-or-later like vkd3d, see LICENSE.

*/

#include "config.h"
#include "vkd3d_common.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BUFFER_COUNT 64
#define BUFFER_SIZE 512

static char *get_buffer(void) {
  static char buffers[BUFFER_COUNT][BUFFER_SIZE];
  static unsigned int next;
  return buffers[next++ % BUFFER_COUNT];
}

uint8_t vkd3d_debug_channel_get_flags(struct vkd3d_debug_channel *channel, const char *env) {
  return 0;
}

void vkd3d_debug_channel_printf(struct vkd3d_debug_channel *channel, const char *env, enum vkd3d_debug_class cls,
                                const char *function, const char *fmt, ...) {}

void vkd3d_debug_channel_print_text(struct vkd3d_debug_channel *channel, const char *env, enum vkd3d_debug_class cls,
                                    const char *function, const char *text, size_t size) {}

void vkd3d_dbg_set_log_callback(PFN_vkd3d_log callback) {}

const char *vkd3d_dbg_vsprintf(const char *fmt, va_list args) {
  char *buffer = get_buffer();
  vsnprintf(buffer, BUFFER_SIZE, fmt, args);
  return buffer;
}

const char *vkd3d_dbg_sprintf(const char *fmt, ...) {
  const char *buffer;
  va_list args;
  va_start(args, fmt);
  buffer = vkd3d_dbg_vsprintf(fmt, args);
  va_end(args);
  return buffer;
}

/* the same text as vkd3d makes, some of it ends up in messages */
const char *debugstr_an(const char *str, size_t n) {
  char *buffer, *p;
  if (!str)
    return "(null)";
  if (n == SIZE_MAX)
    n = strlen(str);
  p = buffer = get_buffer();
  *p++ = '"';
  while (n && p <= buffer + BUFFER_SIZE - 9) {
    unsigned char c = (unsigned char)*str++;
    --n;
    if (c == '"' || c == '\\' || c == '\t' || c == '\n' || c == '\r') {
      *p++ = '\\';
      *p++ = c == '\t' ? 't' : c == '\n' ? 'n' : c == '\r' ? 'r' : (char)c;
    } else if (c >= 0x20 && c < 0x7f) {
      *p++ = (char)c;
    } else {
      p += snprintf(p, 4, "\\%02x", c);
    }
  }
  *p++ = '"';
  strcpy(p, n ? "..." : "");
  return buffer;
}

const char *debugstr_a(const char *str) { return debugstr_an(str, SIZE_MAX); }

/* options of the environment */
uint64_t vkd3d_parse_debug_options(const char *string, const struct vkd3d_debug_option *options, unsigned int count) {
  return 0;
}
