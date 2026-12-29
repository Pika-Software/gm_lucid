/*

The native entry points, see lucid_shader.h.

vkd3d is not made for shaders from strangers: fuzzing finds writes to freed memory in it. But every server a player joins can
send one. So the native library is the WebAssembly module, translated to C by wasm2c: machine code, but it can only reach its
own memory and the imports below, and everything it does wrong ends in wasm_rt_trap().

Every job gets a new instance, nothing is left of the one before.

LGPL-2.1-or-later like vkd3d, see LICENSE.

*/

#include "hlslc.h"
#include "lucid_shader.h"

#include <setjmp.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define EXPORT __declspec(dllexport)
/* longjmp of Windows unwinds with SEH and needs tables for every frame, nothing here needs unwinding */
typedef void *jump_buffer[5];
#define JUMP_SET(buffer) __builtin_setjmp(buffer)
#define JUMP(buffer) __builtin_longjmp(buffer, 1)
#else
#include <pthread.h>
#include <time.h>
#define EXPORT __attribute__((visibility("default")))
typedef jmp_buf jump_buffer;
#define JUMP_SET(buffer) _setjmp(buffer)
#define JUMP(buffer) _longjmp(buffer, 1)
#endif

_Thread_local uintptr_t sandbox_stack_floor;
_Thread_local uint32_t sandbox_ticks;

static _Thread_local struct {
  const lucid_shader_job *job;
  w2c_hlslc instance;
  bool running; /* `instance` has memory */
  uint64_t end_ms;
  const char *reason;
  jump_buffer jump;
} state;

static uint64_t now_ms(void) {
#ifdef _WIN32
  return GetTickCount64();
#else
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  return (uint64_t)time.tv_sec * 1000 + (uint64_t)time.tv_nsec / 1000000;
#endif
}

static void __attribute__((noreturn)) stop(const char *reason) {
  state.reason = reason;
  JUMP(state.jump);
}

/* The runtime of wasm2c, only what this module uses. The original does not check if there is memory. */

void wasm_rt_trap(wasm_rt_trap_t code) { stop("internal error of the compiler"); }

void wasm_rt_allocate_memory(wasm_rt_memory_t *memory, uint64_t pages, uint64_t max_pages, bool is64, uint32_t page_size) {
  memory->data = calloc(pages, page_size);
  if (!memory->data)
    stop("out of memory");
  memory->size = pages * page_size;
  memory->pages = pages;
  memory->max_pages = max_pages;
  memory->page_size = page_size;
  memory->is64 = is64;
}

/* the module gets -1 like from every WebAssembly engine, its malloc returns NULL then */
uint64_t wasm_rt_grow_memory(wasm_rt_memory_t *memory, uint64_t delta) {
  const uint64_t old = memory->pages, pages = old + delta;
  uint8_t *data;
  if (!delta)
    return old;
  if (pages < old || pages > memory->max_pages)
    return (uint64_t)-1;
  if (pages * memory->page_size > state.job->memory_limit)
    stop("the shader needs too much memory");
  data = realloc(memory->data, pages * memory->page_size);
  if (!data)
    return (uint64_t)-1;
  memset(data + memory->size, 0, delta * memory->page_size);
  memory->data = data;
  memory->size = pages * memory->page_size;
  memory->pages = pages;
  return old;
}

void wasm_rt_free_memory(wasm_rt_memory_t *memory) { free(memory->data); }

void wasm_rt_allocate_funcref_table(wasm_rt_funcref_table_t *table, uint32_t size, uint32_t max_size) {
  table->data = calloc(size, sizeof(*table->data));
  if (!table->data)
    stop("out of memory");
  table->size = size;
  table->max_size = max_size;
}

void wasm_rt_free_funcref_table(wasm_rt_funcref_table_t *table) { free(table->data); }

bool wasm_rt_is_initialized(void) { return true; }

/* called by the start of the functions, see sandbox.h */
void sandbox_check(void) {
  const lucid_shader_job *job = state.job;
  if ((uintptr_t)__builtin_frame_address(0) < sandbox_stack_floor)
    stop("the shader is nested too deeply");
  if (job->cancelled && job->cancelled(job->context))
    stop("cancelled");
  if (now_ms() >= state.end_ms)
    stop("the shader takes too long");
}

/* the lowest address of the stack that is still safe for a call into the C library */
static uintptr_t stack_floor(void) {
  uintptr_t low = 0;
#if defined(_WIN32)
  ULONG_PTR end, begin;
  GetCurrentThreadStackLimits(&end, &begin);
  low = end;
#elif defined(__APPLE__)
  low = (uintptr_t)pthread_get_stackaddr_np(pthread_self()) - pthread_get_stacksize_np(pthread_self());
#else
  pthread_attr_t attributes;
  void *end;
  size_t size;
  if (!pthread_getattr_np(pthread_self(), &attributes)) {
    if (!pthread_attr_getstack(&attributes, &end, &size))
      low = (uintptr_t)end;
    pthread_attr_destroy(&attributes);
  }
#endif
  return low + 128 * 1024;
}

/* The imports: there are no files, no environment and no output. */

void w2c_env_emscripten_notify_memory_growth(struct w2c_env *env, u32 index) {}

enum { BADF = 8 };

static void store(u32 at, u32 value) {
  wasm_rt_memory_t *memory = &state.instance.w2c_memory;
  if ((u64)at + 4 > memory->size)
    wasm_rt_trap(WASM_RT_TRAP_OOB);
  memcpy(memory->data + at, &value, 4);
}

u32 w2c_wasi__snapshot__preview1_environ_get(struct w2c_wasi__snapshot__preview1 *w, u32 a, u32 b) { return 0; }
u32 w2c_wasi__snapshot__preview1_environ_sizes_get(struct w2c_wasi__snapshot__preview1 *w, u32 count, u32 size) {
  store(count, 0);
  store(size, 0);
  return 0;
}
u32 w2c_wasi__snapshot__preview1_fd_close(struct w2c_wasi__snapshot__preview1 *w, u32 a) { return BADF; }
u32 w2c_wasi__snapshot__preview1_fd_read(struct w2c_wasi__snapshot__preview1 *w, u32 a, u32 b, u32 c, u32 d) { return BADF; }
u32 w2c_wasi__snapshot__preview1_fd_seek(struct w2c_wasi__snapshot__preview1 *w, u32 a, u64 b, u32 c, u32 d) { return BADF; }
u32 w2c_wasi__snapshot__preview1_fd_write(struct w2c_wasi__snapshot__preview1 *w, u32 a, u32 b, u32 c, u32 d) { return BADF; }
void w2c_wasi__snapshot__preview1_proc_exit(struct w2c_wasi__snapshot__preview1 *w, u32 code) {
  stop("internal error of the compiler");
}

/* What the module says about its memory is not trusted either. */
static const char *view(u32 at, size_t size) {
  const wasm_rt_memory_t *memory = &state.instance.w2c_memory;
  if (at > memory->size || size > memory->size - at)
    wasm_rt_trap(WASM_RT_TRAP_OOB);
  return (const char *)memory->data + at;
}

EXPORT int lucid_shader_version(void) { return LUCID_SHADER_VERSION; }

EXPORT void lucid_shader_release(void) {
  if (state.running)
    wasm2c_hlslc_free(&state.instance);
  state.running = false;
}

EXPORT void lucid_shader_compile(const lucid_shader_job *job, lucid_shader_result *result) {
  u32 at;

  lucid_shader_release();
  state.job = job;
  state.end_ms = now_ms() + job->time_limit_ms;
  sandbox_stack_floor = stack_floor();
  sandbox_ticks = 0;

  if (JUMP_SET(state.jump)) {
    lucid_shader_release();
    result->status = -1;
    result->output = "";
    result->output_size = 0;
    result->messages = state.reason;
    result->messages_size = strlen(state.reason);
    return;
  }

  memset(&state.instance, 0, sizeof(state.instance));
  state.running = true;
  wasm2c_hlslc_instantiate(&state.instance, NULL, NULL);
  w2c_hlslc_0x5Finitialize(&state.instance);

  if (job->request_size > job->memory_limit || job->request_size > UINT32_MAX / 2)
    stop("the shader needs too much memory");
  at = w2c_hlslc_vkw_alloc(&state.instance, (u32)job->request_size);
  if (!at)
    stop("the shader needs too much memory");
  memcpy((char *)view(at, job->request_size), job->request, job->request_size);

  result->status = (int)w2c_hlslc_vkw_job(&state.instance, at, (u32)job->request_size);
  result->output_size = w2c_hlslc_vkw_out_size(&state.instance);
  result->output = view(w2c_hlslc_vkw_out(&state.instance), result->output_size);
  result->messages_size = w2c_hlslc_vkw_msgs_size(&state.instance);
  result->messages = view(w2c_hlslc_vkw_msgs(&state.instance), result->messages_size);
}
