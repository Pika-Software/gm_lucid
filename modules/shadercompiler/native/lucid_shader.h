#ifndef LUCID_SHADER_H
#define LUCID_SHADER_H

/* The native build, a separate library next to lucid: vkd3d is LGPL, so everybody can replace it with an own build. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* raised with every change of this file */
#define LUCID_SHADER_VERSION 1

typedef struct lucid_shader_job {
  const uint8_t *request; /* the format of vkw_job, see README.md */
  size_t request_size;
  size_t memory_limit;
  uint32_t time_limit_ms;
  /* asked from time to time, nonzero abandons the job */
  int (*cancelled)(void *context);
  void *context;
} lucid_shader_job;

/* The strings belong to the thread and live until its next lucid_shader_compile or lucid_shader_release. */
typedef struct lucid_shader_result {
  int status; /* < 0 is an error, then `messages` has the reason */
  const char *output;
  size_t output_size;
  const char *messages;
  size_t messages_size;
} lucid_shader_result;

typedef int (*lucid_shader_version_function)(void);
typedef void (*lucid_shader_compile_function)(const lucid_shader_job *job, lucid_shader_result *result);
typedef void (*lucid_shader_release_function)(void);

#ifdef __cplusplus
}
#endif
#endif
