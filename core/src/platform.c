#include "jbn/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>

#ifdef JBN_PLATFORM_WINDOWS
#include <windows.h>
#include <direct.h>   /* _mkdir */
#else
#include <sys/stat.h>
#endif

/* --- Network init/cleanup --- */

int jbn_net_init(void)
{
#ifdef JBN_PLATFORM_WINDOWS
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0 ? 0 : -1;
#else
    return 0;
#endif
}

void jbn_net_cleanup(void)
{
#ifdef JBN_PLATFORM_WINDOWS
    WSACleanup();
#endif
}

int jbn_socket_set_nonblocking(jbn_socket_t sock)
{
#ifdef JBN_PLATFORM_WINDOWS
    u_long mode = 1;
    return ioctlsocket(sock, FIONBIO, &mode) == 0 ? 0 : -1;
#else
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags < 0)
        return -1;
    return fcntl(sock, F_SETFL, flags | O_NONBLOCK);
#endif
}

int jbn_socket_set_reuseaddr(jbn_socket_t sock)
{
    int opt = 1;
    return setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
                      (const char *)&opt, sizeof(opt));
}

jbn_socket_t jbn_socket_udp_bind(int family, int port)
{
    jbn_socket_t sock = socket(family, SOCK_DGRAM, 0);
    if (sock == JBN_INVALID_SOCKET)
        return JBN_INVALID_SOCKET;

    jbn_socket_set_reuseaddr(sock);

    if (family == AF_INET6)
        jbn_socket_set_v6only(sock);

    jbn_sockaddr_t addr;
    memset(&addr, 0, sizeof(addr));

    if (family == AF_INET) {
        addr.v4.sin_family = AF_INET;
        addr.v4.sin_port = htons((uint16_t)port);
        addr.v4.sin_addr.s_addr = INADDR_ANY;
        if (bind(sock, &addr.sa, sizeof(addr.v4)) < 0) {
            jbn_closesocket(sock);
            return JBN_INVALID_SOCKET;
        }
    } else {
        addr.v6.sin6_family = AF_INET6;
        addr.v6.sin6_port = htons((uint16_t)port);
        addr.v6.sin6_addr = in6addr_any;
        if (bind(sock, &addr.sa, sizeof(addr.v6)) < 0) {
            jbn_closesocket(sock);
            return JBN_INVALID_SOCKET;
        }
    }

    jbn_socket_set_nonblocking(sock);
    return sock;
}

int jbn_socket_set_v6only(jbn_socket_t sock)
{
    int opt = 1;
    return setsockopt(sock, IPPROTO_IPV6, IPV6_V6ONLY,
                      (const char *)&opt, sizeof(opt));
}

char *jbn_addr_to_string(const jbn_sockaddr_t *addr, char *out, size_t out_len)
{
    if (!addr || !out || out_len == 0)
        return NULL;

    if (addr->sa.sa_family == AF_INET) {
        char ip[INET_ADDRSTRLEN];
        if (!inet_ntop(AF_INET, &addr->v4.sin_addr, ip, sizeof(ip)))
            return NULL;
        snprintf(out, out_len, "%s:%d", ip, ntohs(addr->v4.sin_port));
    } else if (addr->sa.sa_family == AF_INET6) {
        char ip[INET6_ADDRSTRLEN];
        if (!inet_ntop(AF_INET6, &addr->v6.sin6_addr, ip, sizeof(ip)))
            return NULL;
        snprintf(out, out_len, "[%s]:%d", ip, ntohs(addr->v6.sin6_port));
    } else {
        return NULL;
    }
    return out;
}

int jbn_string_to_addr(const char *str, jbn_sockaddr_t *out)
{
    if (!str || !out)
        return -1;

    memset(out, 0, sizeof(*out));

    /* IPv6 bracket notation: [addr]:port */
    if (str[0] == '[') {
        const char *close = strchr(str, ']');
        if (!close)
            return -1;
        size_t len = (size_t)(close - str - 1);
        if (len >= INET6_ADDRSTRLEN)
            return -1;

        char ip[INET6_ADDRSTRLEN];
        memcpy(ip, str + 1, len);
        ip[len] = '\0';

        int port = 0;
        if (close[1] == ':')
            port = atoi(close + 2);

        out->v6.sin6_family = AF_INET6;
        out->v6.sin6_port = htons((uint16_t)port);
        if (inet_pton(AF_INET6, ip, &out->v6.sin6_addr) != 1)
            return -1;
        return 0;
    }

    /* IPv4: addr:port  — look for exactly one colon */
    const char *colon = strrchr(str, ':');
    if (!colon)
        return -1;

    size_t ip_len = (size_t)(colon - str);
    if (ip_len >= INET_ADDRSTRLEN)
        return -1;

    char ip[INET_ADDRSTRLEN];
    memcpy(ip, str, ip_len);
    ip[ip_len] = '\0';

    out->v4.sin_family = AF_INET;
    out->v4.sin_port = htons((uint16_t)atoi(colon + 1));
    if (inet_pton(AF_INET, ip, &out->v4.sin_addr) != 1)
        return -1;
    return 0;
}

/* --- Data directory --- */

static char data_dir_buf[512];

const char *jbn_platform_data_dir(void)
{
    if (data_dir_buf[0])
        return data_dir_buf;

#ifdef JBN_PLATFORM_PS5
    snprintf(data_dir_buf, sizeof(data_dir_buf), "/data/jbn");
#elif defined(JBN_PLATFORM_WINDOWS)
    const char *appdata = getenv("APPDATA");
    if (appdata)
        snprintf(data_dir_buf, sizeof(data_dir_buf), "%s\\jbn", appdata);
    else
        snprintf(data_dir_buf, sizeof(data_dir_buf), ".\\jbn");
#elif defined(JBN_PLATFORM_MACOS)
    const char *home = getenv("HOME");
    if (home)
        snprintf(data_dir_buf, sizeof(data_dir_buf),
                 "%s/Library/Application Support/jbn", home);
    else
        snprintf(data_dir_buf, sizeof(data_dir_buf), "./jbn");
#else
    const char *xdg = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");
    if (xdg)
        snprintf(data_dir_buf, sizeof(data_dir_buf), "%s/jbn", xdg);
    else if (home)
        snprintf(data_dir_buf, sizeof(data_dir_buf), "%s/.local/share/jbn", home);
    else
        snprintf(data_dir_buf, sizeof(data_dir_buf), "./jbn");
#endif

    return data_dir_buf;
}

int jbn_platform_mkdir(const char *path)
{
#ifdef JBN_PLATFORM_WINDOWS
    return _mkdir(path);
#else
    return mkdir(path, 0755);
#endif
}

/* --- Random --- */

int jbn_platform_random(uint8_t *buf, size_t len)
{
#ifdef JBN_PLATFORM_WINDOWS
    /* BCryptGenRandom or RtlGenRandom */
    HMODULE advapi = LoadLibraryA("advapi32.dll");
    if (!advapi)
        return -1;
    typedef BOOLEAN (WINAPI *RtlGenRandom_t)(PVOID, ULONG);
    RtlGenRandom_t fn = (RtlGenRandom_t)GetProcAddress(advapi, "SystemFunction036");
    int ok = fn && fn(buf, (ULONG)len);
    FreeLibrary(advapi);
    return ok ? 0 : -1;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f)
        return -1;
    size_t n = fread(buf, 1, len, f);
    fclose(f);
    return (n == len) ? 0 : -1;
#endif
}

/* --- Time --- */

uint64_t jbn_platform_time_ms(void)
{
#ifdef JBN_PLATFORM_WINDOWS
    LARGE_INTEGER freq, count;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&count);
    return (uint64_t)(count.QuadPart * 1000 / freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

uint64_t jbn_platform_time_s(void)
{
    return (uint64_t)time(NULL);
}

/* --- Logging --- */

static const char *level_str[] = { "DBG", "INF", "WRN", "ERR" };

void jbn_log(jbn_log_level_t level, const char *fmt, ...)
{
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char timebuf[16];
    strftime(timebuf, sizeof(timebuf), "%H:%M:%S", tm);

    fprintf(stderr, "[jbn %s %s] ", timebuf, level_str[level]);

    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);

    fprintf(stderr, "\n");
}
