#ifndef JBN_PLATFORM_H
#define JBN_PLATFORM_H

/*
 * Platform abstraction layer.
 *
 * Isolates OS-specific APIs so the core library compiles on:
 * - PS5 (FreeBSD-based, prospero-clang)
 * - macOS (for development and future crossplay client)
 * - Windows (future crossplay client)
 * - Linux (development/testing)
 */

/* Platform detection */
#if defined(__PS5__) || defined(__PROSPERO__)
    #define JBN_PLATFORM_PS5 1
    #define JBN_PLATFORM_NAME "ps5"
#elif defined(_WIN32) || defined(_WIN64)
    #define JBN_PLATFORM_WINDOWS 1
    #define JBN_PLATFORM_NAME "windows"
#elif defined(__APPLE__)
    #define JBN_PLATFORM_MACOS 1
    #define JBN_PLATFORM_NAME "macos"
#elif defined(__linux__)
    #define JBN_PLATFORM_LINUX 1
    #define JBN_PLATFORM_NAME "linux"
#else
    #define JBN_PLATFORM_POSIX 1
    #define JBN_PLATFORM_NAME "posix"
#endif

/* POSIX-like platforms (everything except Windows) */
#if !defined(JBN_PLATFORM_WINDOWS)
    #define JBN_PLATFORM_HAS_POSIX 1
#endif

#include <stdint.h>
#include <stddef.h>

/* --- Sockets --- */

#ifdef JBN_PLATFORM_WINDOWS
    #include <winsock2.h>
    #include <ws2tcpip.h>
    typedef SOCKET jbn_socket_t;
    #define JBN_INVALID_SOCKET INVALID_SOCKET
    #define jbn_closesocket closesocket
#else
    #include <sys/socket.h>
    #include <netinet/in.h>
    #include <arpa/inet.h>
    #include <unistd.h>
    #include <fcntl.h>
    #include <poll.h>
    typedef int jbn_socket_t;
    #define JBN_INVALID_SOCKET (-1)
    #define jbn_closesocket close
#endif

int  jbn_net_init(void);
void jbn_net_cleanup(void);
int  jbn_socket_set_nonblocking(jbn_socket_t sock);
int  jbn_socket_set_reuseaddr(jbn_socket_t sock);

/* --- IPC path --- */

/*
 * On PS5: Unix domain sockets at /data/jbn/jbn.sock
 * On desktop: TCP loopback on port 16881 (avoids Unix socket path issues on Windows)
 */
#ifdef JBN_PLATFORM_WINDOWS
    #define JBN_IPC_USE_TCP 1
    #define JBN_IPC_TCP_PORT 16881
#else
    #define JBN_IPC_USE_UNIX 1
#endif

/* --- Filesystem --- */

#ifdef JBN_PLATFORM_PS5
    #define JBN_PATH_SEP "/"
    #define JBN_DEFAULT_DATA_DIR "/data/jbn"
#elif defined(JBN_PLATFORM_WINDOWS)
    #define JBN_PATH_SEP "\\"
    #define JBN_DEFAULT_DATA_DIR NULL  /* Resolved at runtime: %APPDATA%/jbn */
#else
    #define JBN_PATH_SEP "/"
    #define JBN_DEFAULT_DATA_DIR NULL  /* Resolved at runtime: ~/.local/share/jbn */
#endif

const char *jbn_platform_data_dir(void);
int         jbn_platform_mkdir(const char *path);

/* --- Random --- */

int jbn_platform_random(uint8_t *buf, size_t len);

/* --- Time --- */

uint64_t jbn_platform_time_ms(void);  /* Monotonic milliseconds */
uint64_t jbn_platform_time_s(void);   /* Unix epoch seconds */

/* --- Logging --- */

typedef enum jbn_log_level {
    JBN_LOG_DEBUG,
    JBN_LOG_INFO,
    JBN_LOG_WARN,
    JBN_LOG_ERROR,
} jbn_log_level_t;

void jbn_log(jbn_log_level_t level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

#define JBN_LOG_DEBUG(...) jbn_log(JBN_LOG_DEBUG, __VA_ARGS__)
#define JBN_LOG_INFO(...)  jbn_log(JBN_LOG_INFO, __VA_ARGS__)
#define JBN_LOG_WARN(...)  jbn_log(JBN_LOG_WARN, __VA_ARGS__)
#define JBN_LOG_ERROR(...) jbn_log(JBN_LOG_ERROR, __VA_ARGS__)

#endif
