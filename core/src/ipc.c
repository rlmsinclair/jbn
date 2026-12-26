#include "jbn/ipc.h"
#include "jbn/config.h"
#include "jbn/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#ifdef JBN_PLATFORM_HAS_POSIX
#include <unistd.h>
#include <sys/socket.h>
#include <fcntl.h>
#ifdef JBN_IPC_USE_UNIX
#include <sys/un.h>
#endif
#ifdef JBN_IPC_USE_TCP
#include <netinet/in.h>
#include <arpa/inet.h>
#endif
#endif

#ifdef JBN_PLATFORM_WINDOWS
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

/* Portable close for IPC file descriptors */
#ifdef JBN_PLATFORM_WINDOWS
#define ipc_close closesocket
#else
#define ipc_close close
#endif

#define MAX_IPC_CLIENTS 8

struct jbn_ipc_server {
    int             listen_fd;
    int             client_fds[MAX_IPC_CLIENTS];
    int             client_count;
    char            sock_path[256];
    jbn_ipc_msg_cb  on_msg;
    void           *ctx;

    /* Per-client receive buffers */
    struct {
        uint8_t  buf[JBN_IPC_MAX_MSG_SIZE + JBN_IPC_HEADER_SIZE];
        size_t   used;
    } recv_bufs[MAX_IPC_CLIENTS];
};

struct jbn_ipc_client {
    int    fd;
    char   sock_path[256];

    uint8_t recv_buf[JBN_IPC_MAX_MSG_SIZE + JBN_IPC_HEADER_SIZE];
    size_t  recv_used;
};

static int set_nonblocking(int fd)
{
#ifdef JBN_PLATFORM_WINDOWS
    u_long mode = 1;
    return ioctlsocket((SOCKET)fd, FIONBIO, &mode) == 0 ? 0 : -1;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#endif
}

static int send_framed(int fd, uint32_t seq, const char *json)
{
    (void)seq;

    size_t json_len = strlen(json);
    if (json_len > JBN_IPC_MAX_MSG_SIZE)
        return -1;

    uint32_t frame_len = (uint32_t)json_len;
    uint8_t header[JBN_IPC_HEADER_SIZE];
    header[0] = frame_len & 0xFF;
    header[1] = (frame_len >> 8) & 0xFF;
    header[2] = (frame_len >> 16) & 0xFF;
    header[3] = (frame_len >> 24) & 0xFF;

#ifdef JBN_PLATFORM_WINDOWS
    /* Windows lacks sendmsg/iovec -- use two send() calls.
     * TCP_NODELAY would help here, but for small IPC messages this is fine. */
    int s1 = send((SOCKET)fd, (const char *)header, JBN_IPC_HEADER_SIZE, 0);
    if (s1 != JBN_IPC_HEADER_SIZE)
        return -1;
    int s2 = send((SOCKET)fd, json, (int)json_len, 0);
    return (s2 == (int)json_len) ? 0 : -1;
#else
    struct iovec iov[2] = {
        { .iov_base = header, .iov_len = JBN_IPC_HEADER_SIZE },
        { .iov_base = (void *)json, .iov_len = json_len },
    };
    struct msghdr msg = { .msg_iov = iov, .msg_iovlen = 2 };

    ssize_t sent = sendmsg(fd, &msg, 0);
    return (sent == (ssize_t)(JBN_IPC_HEADER_SIZE + json_len)) ? 0 : -1;
#endif
}

/* Try to extract complete messages from a receive buffer */
static int process_recv_buf(uint8_t *buf, size_t *used,
                            jbn_ipc_msg_cb on_msg, void *ctx, int client_fd)
{
    int count = 0;

    while (*used >= JBN_IPC_HEADER_SIZE) {
        uint32_t frame_len = buf[0] | (buf[1] << 8) | (buf[2] << 16) | (buf[3] << 24);

        if (frame_len > JBN_IPC_MAX_MSG_SIZE)
            return -1;

        if (*used < JBN_IPC_HEADER_SIZE + frame_len)
            break;

        char *json = malloc(frame_len + 1);
        if (!json)
            return -1;

        memcpy(json, buf + JBN_IPC_HEADER_SIZE, frame_len);
        json[frame_len] = '\0';

        jbn_ipc_msg_t msg = {
            .seq = 0,
            .json = json,
            .json_len = frame_len,
        };

        on_msg(ctx, client_fd, &msg);
        free(json);

        size_t consumed = JBN_IPC_HEADER_SIZE + frame_len;
        memmove(buf, buf + consumed, *used - consumed);
        *used -= consumed;
        count++;
    }

    return count;
}

/* --- Server --- */

jbn_ipc_server_t *jbn_ipc_server_create(const char *sock_path,
                                         jbn_ipc_msg_cb on_msg, void *ctx)
{
    jbn_ipc_server_t *srv = calloc(1, sizeof(*srv));
    if (!srv)
        return NULL;

    srv->listen_fd = -1;
    srv->on_msg = on_msg;
    srv->ctx = ctx;
    snprintf(srv->sock_path, sizeof(srv->sock_path), "%s", sock_path);

    for (int i = 0; i < MAX_IPC_CLIENTS; i++)
        srv->client_fds[i] = -1;

#ifdef JBN_IPC_USE_TCP
    /* Windows: TCP loopback on 127.0.0.1:JBN_IPC_TCP_PORT */
    (void)sock_path;  /* Path unused on Windows */

    srv->listen_fd = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv->listen_fd < 0) {
        free(srv);
        return NULL;
    }

    int opt = 1;
    setsockopt(srv->listen_fd, SOL_SOCKET, SO_REUSEADDR,
               (const char *)&opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(JBN_IPC_TCP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(srv->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(srv->listen_fd, 4) < 0) {
        ipc_close(srv->listen_fd);
        free(srv);
        return NULL;
    }
#else
    /* POSIX: Unix domain socket */
    unlink(sock_path);

    srv->listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv->listen_fd < 0) {
        free(srv);
        return NULL;
    }

    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);

    if (bind(srv->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(srv->listen_fd, 4) < 0) {
        close(srv->listen_fd);
        free(srv);
        return NULL;
    }
#endif

    set_nonblocking(srv->listen_fd);
    return srv;
}

void jbn_ipc_server_destroy(jbn_ipc_server_t *srv)
{
    if (!srv)
        return;

    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (srv->client_fds[i] >= 0)
            ipc_close(srv->client_fds[i]);
    }

    if (srv->listen_fd >= 0)
        ipc_close(srv->listen_fd);

#ifdef JBN_IPC_USE_UNIX
    unlink(srv->sock_path);
#endif
    free(srv);
}

int jbn_ipc_server_fd(const jbn_ipc_server_t *srv)
{
    return srv->listen_fd;
}

int jbn_ipc_server_accept(jbn_ipc_server_t *srv)
{
#ifdef JBN_PLATFORM_WINDOWS
    int fd = (int)accept(srv->listen_fd, NULL, NULL);
#else
    int fd = accept(srv->listen_fd, NULL, NULL);
#endif
    if (fd < 0)
        return -1;

    set_nonblocking(fd);

    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (srv->client_fds[i] < 0) {
            srv->client_fds[i] = fd;
            srv->recv_bufs[i].used = 0;
            srv->client_count++;
            return fd;
        }
    }

    /* No slot available */
    ipc_close(fd);
    return -1;
}

int jbn_ipc_server_process(jbn_ipc_server_t *srv, int client_fd)
{
    int slot = -1;
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (srv->client_fds[i] == client_fd) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -1;

#ifdef JBN_PLATFORM_WINDOWS
    int n = recv((SOCKET)client_fd,
                 (char *)(srv->recv_bufs[slot].buf + srv->recv_bufs[slot].used),
                 (int)(sizeof(srv->recv_bufs[slot].buf) - srv->recv_bufs[slot].used),
                 0);
#else
    ssize_t n = recv(client_fd,
                     srv->recv_bufs[slot].buf + srv->recv_bufs[slot].used,
                     sizeof(srv->recv_bufs[slot].buf) - srv->recv_bufs[slot].used,
                     0);
#endif

    if (n <= 0) {
        /* Client disconnected */
        ipc_close(client_fd);
        srv->client_fds[slot] = -1;
        srv->recv_bufs[slot].used = 0;
        srv->client_count--;
        return -1;
    }

    srv->recv_bufs[slot].used += n;

    return process_recv_buf(srv->recv_bufs[slot].buf, &srv->recv_bufs[slot].used,
                            srv->on_msg, srv->ctx, client_fd);
}

int jbn_ipc_server_send(jbn_ipc_server_t *srv, int client_fd,
                        uint32_t seq, const char *json)
{
    (void)srv;
    return send_framed(client_fd, seq, json);
}

int jbn_ipc_server_broadcast(jbn_ipc_server_t *srv, const char *json)
{
    int sent = 0;
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (srv->client_fds[i] >= 0) {
            if (send_framed(srv->client_fds[i], 0, json) == 0)
                sent++;
        }
    }
    return sent;
}

int jbn_ipc_server_get_client_fds(const jbn_ipc_server_t *srv, int *fds, int max)
{
    int count = 0;
    for (int i = 0; i < MAX_IPC_CLIENTS && count < max; i++) {
        if (srv->client_fds[i] >= 0)
            fds[count++] = srv->client_fds[i];
    }
    return count;
}

/* --- Client --- */

jbn_ipc_client_t *jbn_ipc_client_create(const char *sock_path)
{
    jbn_ipc_client_t *cli = calloc(1, sizeof(*cli));
    if (!cli)
        return NULL;

    cli->fd = -1;
    snprintf(cli->sock_path, sizeof(cli->sock_path), "%s", sock_path);
    return cli;
}

void jbn_ipc_client_destroy(jbn_ipc_client_t *cli)
{
    if (!cli)
        return;
    if (cli->fd >= 0)
        ipc_close(cli->fd);
    free(cli);
}

int jbn_ipc_client_fd(const jbn_ipc_client_t *cli)
{
    return cli->fd;
}

int jbn_ipc_client_connect(jbn_ipc_client_t *cli)
{
    if (cli->fd >= 0)
        return 0;

#ifdef JBN_IPC_USE_TCP
    /* Windows: connect to TCP loopback */
    cli->fd = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (cli->fd < 0)
        return -1;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(JBN_IPC_TCP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(cli->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ipc_close(cli->fd);
        cli->fd = -1;
        return -1;
    }
#else
    /* POSIX: Unix domain socket */
    cli->fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (cli->fd < 0)
        return -1;

    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", cli->sock_path);

    if (connect(cli->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(cli->fd);
        cli->fd = -1;
        return -1;
    }
#endif

    set_nonblocking(cli->fd);
    return 0;
}

int jbn_ipc_client_send(jbn_ipc_client_t *cli, uint32_t seq, const char *json)
{
    if (cli->fd < 0)
        return -1;
    return send_framed(cli->fd, seq, json);
}

int jbn_ipc_client_recv(jbn_ipc_client_t *cli, jbn_ipc_msg_t *msg)
{
    if (cli->fd < 0)
        return -1;

#ifdef JBN_PLATFORM_WINDOWS
    int n = recv(cli->fd,
                 (char *)(cli->recv_buf + cli->recv_used),
                 (int)(sizeof(cli->recv_buf) - cli->recv_used),
                 0);
#else
    ssize_t n = recv(cli->fd,
                     cli->recv_buf + cli->recv_used,
                     sizeof(cli->recv_buf) - cli->recv_used,
                     MSG_DONTWAIT);
#endif

    if (n > 0)
        cli->recv_used += n;

    if (cli->recv_used < JBN_IPC_HEADER_SIZE)
        return 0;

    uint32_t frame_len = cli->recv_buf[0] |
                         (cli->recv_buf[1] << 8) |
                         (cli->recv_buf[2] << 16) |
                         (cli->recv_buf[3] << 24);

    if (frame_len > JBN_IPC_MAX_MSG_SIZE)
        return -1;

    if (cli->recv_used < JBN_IPC_HEADER_SIZE + frame_len)
        return 0;

    msg->json = malloc(frame_len + 1);
    if (!msg->json)
        return -1;

    memcpy(msg->json, cli->recv_buf + JBN_IPC_HEADER_SIZE, frame_len);
    msg->json[frame_len] = '\0';
    msg->json_len = frame_len;
    msg->seq = 0;

    size_t consumed = JBN_IPC_HEADER_SIZE + frame_len;
    memmove(cli->recv_buf, cli->recv_buf + consumed, cli->recv_used - consumed);
    cli->recv_used -= consumed;

    return 1;
}

void jbn_ipc_msg_free(jbn_ipc_msg_t *msg)
{
    free(msg->json);
    msg->json = NULL;
    msg->json_len = 0;
}
