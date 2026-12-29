/*

Hand-written replacement for vkd3d's autoconf config.h
(wasm32, clang builtins, __sync atomics)

*/

#define PACKAGE_VERSION "2.2"
#define PACKAGE_STRING "vkd3d 2.2"
#define HAVE_BUILTIN_CLZ 1
#define HAVE_BUILTIN_POPCOUNT 1
#define HAVE_BUILTIN_ADD_OVERFLOW 1
#define HAVE_BUILTIN_MUL_OVERFLOW 1
#define HAVE_SYNC_ADD_AND_FETCH 1
#define HAVE_SYNC_BOOL_COMPARE_AND_SWAP 1


/* The arguments of a trace are evaluated even if nobody reads it. VKD3D_NO_TRACE_MESSAGES does not compile with 2.2. */
#define VKW_NOTHING(...) do { } while (0)
#define TRACE VKW_NOTHING
#define TRACE_(channel) VKW_NOTHING
#define TRACE_TEXT(...) VKW_NOTHING()
#define TRACE_TEXT_(...) VKW_NOTHING()
