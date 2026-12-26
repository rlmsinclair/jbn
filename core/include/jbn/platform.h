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

/*
 * ssize_t is not defined by MSVC.  MinGW provides it via <sys/types.h>.
 */
#if defined(JBN_PLATFORM_WINDOWS) && defined(_MSC_VER)
    #include <basetsd.h>
    typedef SSIZE_T ssize_t;
#endif

/*
 * MSG_DONTWAIT is POSIX-only.  On Windows the sockets are set to
 * non-blocking mode so flag 0 gives the same behaviour.
 */
#ifdef JBN_PLATFORM_WINDOWS
    #ifndef MSG_DONTWAIT
        #define MSG_DONTWAIT 0
    #endif
#endif

/* Address family aliases */
#define JBN_AF_INET   AF_INET
#define JBN_AF_INET6  AF_INET6

/*
 * Unified socket address that holds either IPv4 or IPv6.
 * Access through .sa_family to determine which member is active.
 */
typedef union jbn_sockaddr {
    struct sockaddr         sa;
    struct sockaddr_in      v4;
    struct sockaddr_in6     v6;
    struct sockaddr_storage ss;
} jbn_sockaddr_t;

int  jbn_net_init(void);
void jbn_net_cleanup(void);
int  jbn_socket_set_nonblocking(jbn_socket_t sock);
int  jbn_socket_set_reuseaddr(jbn_socket_t sock);

/*
 * Create a non-blocking UDP socket bound to the given port.
 * |family| is JBN_AF_INET or JBN_AF_INET6.
 * Returns socket fd, or JBN_INVALID_SOCKET on failure.
 */
jbn_socket_t jbn_socket_udp_bind(int family, int port);

/*
 * Set IPV6_V6ONLY on an AF_INET6 socket so it does not also
 * receive IPv4 traffic (needed for explicit dual-stack).
 */
int jbn_socket_set_v6only(jbn_socket_t sock);

/*
 * Convert a jbn_sockaddr_t to a human-readable string ("1.2.3.4:5678" or
 * "[::1]:5678").  Returns |out| on success, NULL on failure.
 */
char *jbn_addr_to_string(const jbn_sockaddr_t *addr, char *out, size_t out_len);

/*
 * Parse "host:port" or "[host]:port" into a jbn_sockaddr_t.
 * Returns 0 on success, -1 on parse error.
 */
int jbn_string_to_addr(const char *str, jbn_sockaddr_t *out);

/* --- IPC path --- */

/*
 * On PS5: Unix domain sockets at /data/jbn/jbn.sock
 * On desktop: TCP loopback on port 16881 (avoids Unix socket path issues on Windows)
 */
#if defined(JBN_PLATFORM_WINDOWS) || defined(JBN_PLATFORM_PS5)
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

#if defined(__GNUC__) || defined(__clang__)
    #define JBN_PRINTF_FMT(a, b) __attribute__((format(printf, a, b)))
#else
    #define JBN_PRINTF_FMT(a, b)
#endif

void jbn_log(jbn_log_level_t level, const char *fmt, ...)
    JBN_PRINTF_FMT(2, 3);

#define JBN_LOG_DEBUG(...) jbn_log(JBN_LOG_DEBUG, __VA_ARGS__)
#define JBN_LOG_INFO(...)  jbn_log(JBN_LOG_INFO, __VA_ARGS__)
#define JBN_LOG_WARN(...)  jbn_log(JBN_LOG_WARN, __VA_ARGS__)
#define JBN_LOG_ERROR(...) jbn_log(JBN_LOG_ERROR, __VA_ARGS__)

#endif
