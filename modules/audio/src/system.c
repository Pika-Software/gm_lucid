/* The libraries can open files too, which nobody asks them to. With an answer here the module has no imports. 8: "no such file". */
#include <stdint.h>

int __wasi_fd_close(int file) { return (void)file, 8; }
int __wasi_fd_read(int file, const void *parts, uint32_t count, uint32_t *size) { return (void)file, (void)parts, (void)count, (void)size, 8; }
int __wasi_fd_write(int file, const void *parts, uint32_t count, uint32_t *size) { return (void)file, (void)parts, (void)count, (void)size, 8; }
int __wasi_fd_seek(int file, int64_t offset, int from, int64_t *at) { return (void)file, (void)offset, (void)from, (void)at, 8; }
_Noreturn void __wasi_proc_exit(int code) { (void)code, __builtin_trap(); }
