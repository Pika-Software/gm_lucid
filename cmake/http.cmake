# libcurl and what it needs, all static. TLS: Schannel on Windows ( certificates of the system ), mbedTLS elsewhere.
set(BUILD_SHARED_LIBS OFF)
set(CMAKE_POLICY_VERSION_MINIMUM 3.10)

set(CARES_STATIC ON CACHE BOOL "" FORCE)
set(CARES_SHARED OFF CACHE BOOL "" FORCE)
set(CARES_STATIC_PIC ON CACHE BOOL "" FORCE)
set(CARES_INSTALL OFF CACHE BOOL "" FORCE)
set(CARES_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(CARES_BUILD_TESTS OFF CACHE BOOL "" FORCE)
if(MSVC)
    set(CARES_MSVC_STATIC_RUNTIME ON CACHE BOOL "" FORCE)
endif()
FetchContent_Declare(cares
    URL https://github.com/c-ares/c-ares/releases/download/v1.34.9/c-ares-1.34.9.tar.gz
    URL_HASH SHA256=9364b70a12eb59a06830fb488d9357f90100dff0d98b23ea3593a183d43e6f2f)
FetchContent_MakeAvailable(cares)

# names of targets instead of paths: the find modules of curl hand them on to target_link_libraries
set(CARES_INCLUDE_DIR ${cares_SOURCE_DIR}/include CACHE PATH "" FORCE)
set(CARES_LIBRARY c-ares CACHE STRING "" FORCE)

set(ENABLE_LIB_ONLY ON CACHE BOOL "" FORCE)
set(ENABLE_DOC OFF CACHE BOOL "" FORCE)
set(ENABLE_FAILMALLOC OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
if(MSVC)
    set(ENABLE_STATIC_CRT ON CACHE BOOL "" FORCE)
endif()
FetchContent_Declare(nghttp2
    URL https://github.com/nghttp2/nghttp2/releases/download/v1.70.0/nghttp2-1.70.0.tar.xz
    URL_HASH SHA256=e05cb1388eaca3830aded4ccf20044b6e1ac1a61411dcca11b0437c4285c8bc2)
FetchContent_MakeAvailable(nghttp2)
set(NGHTTP2_INCLUDE_DIR ${nghttp2_SOURCE_DIR}/lib/includes CACHE PATH "" FORCE)
set(NGHTTP2_LIBRARY nghttp2_static CACHE STRING "" FORCE)
set(NGHTTP2_USE_STATIC_LIBS ON CACHE BOOL "" FORCE)

if(WIN32)
    set(CURL_USE_SCHANNEL ON CACHE BOOL "" FORCE)
else()
    set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
    set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
    set(TF_PSA_CRYPTO_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
    set(LINK_WITH_PTHREAD ON CACHE BOOL "" FORCE)
    set(TF_PSA_CRYPTO_USER_CONFIG_FILE ${CMAKE_CURRENT_LIST_DIR}/mbedtls_threads.h CACHE FILEPATH "" FORCE)
    FetchContent_Declare(mbedtls
        URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.1.2/mbedtls-4.1.2.tar.bz2
        URL_HASH SHA256=392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126)
    FetchContent_MakeAvailable(mbedtls)

    set(MBEDTLS_INCLUDE_DIR ${mbedtls_SOURCE_DIR}/include CACHE PATH "" FORCE)
    set(MBEDTLS_LIBRARY mbedtls CACHE STRING "" FORCE)
    set(MBEDX509_LIBRARY mbedx509 CACHE STRING "" FORCE)
    set(MBEDCRYPTO_LIBRARY tfpsacrypto CACHE STRING "" FORCE)
    set(CURL_USE_MBEDTLS ON CACHE BOOL "" FORCE)
endif()

# only http and https stay
foreach(protocol DICT FILE FTP GOPHER IMAP IPFS LDAP LDAPS MQTT POP3 RTSP SMTP TELNET TFTP)
    set(CURL_DISABLE_${protocol} ON CACHE BOOL "" FORCE)
endforeach()
foreach(option ENABLE_ARES CURL_ZLIB CURL_DISABLE_INSTALL CURL_DISABLE_NETRC CURL_DISABLE_ALTSVC CURL_DISABLE_HSTS
        CURL_DISABLE_COOKIES CURL_DISABLE_NEGOTIATE_AUTH CURL_DISABLE_KERBEROS_AUTH CURL_DISABLE_AWS CURL_DISABLE_DOH
        CURL_DISABLE_FORM_API CURL_DISABLE_MIME USE_NGHTTP2)
    set(${option} ON CACHE BOOL "" FORCE)
endforeach()
foreach(option CURL_DISABLE_WEBSOCKETS BUILD_CURL_EXE BUILD_LIBCURL_DOCS BUILD_MISC_DOCS ENABLE_CURL_MANUAL BUILD_EXAMPLES CURL_USE_OPENSSL
        CURL_USE_LIBPSL CURL_USE_LIBSSH2 ENABLE_UNIX_SOCKETS USE_LIBIDN2 CURL_BROTLI CURL_ZSTD)
    set(${option} OFF CACHE BOOL "" FORCE)
endforeach()
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
# the path of the machine that builds is worthless on another one, src/core/http.cpp looks for it when it runs
set(CURL_CA_BUNDLE none CACHE STRING "" FORCE)
set(CURL_CA_PATH none CACHE STRING "" FORCE)
FetchContent_Declare(curl
    URL https://github.com/curl/curl/releases/download/curl-8_24_0/curl-8.24.0.tar.xz
    URL_HASH SHA256=fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174)
FetchContent_MakeAvailable(curl)

# parses what clients send to our servers. Its own CMake files would change the type of the whole build
FetchContent_Declare(llhttp
    URL https://github.com/nodejs/llhttp/archive/refs/tags/release/v9.5.0.tar.gz
    URL_HASH SHA256=956d68fbe263eecd774aadc4e8880fdb380526f712745ab4ee1402d251a3b362
    SOURCE_SUBDIR none)
FetchContent_MakeAvailable(llhttp)
add_library(lucid_llhttp STATIC ${llhttp_SOURCE_DIR}/src/llhttp.c ${llhttp_SOURCE_DIR}/src/http.c ${llhttp_SOURCE_DIR}/src/api.c)
target_include_directories(lucid_llhttp SYSTEM PUBLIC ${llhttp_SOURCE_DIR}/include)
