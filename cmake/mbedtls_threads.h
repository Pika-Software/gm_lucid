/* Appended to the crypto config of mbedTLS: the server and the menu can each run a loop thread in one process. */
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_PTHREAD
