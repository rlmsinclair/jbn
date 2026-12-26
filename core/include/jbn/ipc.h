#ifndef JBN_IPC_H
#define JBN_IPC_H

#include <stdint.h>
#include <stddef.h>

/*
 * IPC protocol between jbn-daemon and jbn-hook / jbn-app.
 * Transport: Unix domain socket at JBN_IPC_SOCK_PATH.
 * Framing: 4-byte LE length prefix + JSON payload.
 * Request/response correlated by uint32 "seq" field.
 * Async events pushed with seq=0.
 */

#define JBN_IPC_HEADER_SIZE 4

typedef struct jbn_ipc_server jbn_ipc_server_t;
typedef struct jbn_ipc_client jbn_ipc_client_t;

typedef struct jbn_ipc_msg {
    uint32_t  seq;
    char     *json;      /* null-terminated JSON string */
    size_t    json_len;
} jbn_ipc_msg_t;

typedef void (*jbn_ipc_msg_cb)(void *ctx, int client_fd, const jbn_ipc_msg_t *msg);

/* Server (daemon side) */
jbn_ipc_server_t *jbn_ipc_server_create(const char *sock_path,
                                         jbn_ipc_msg_cb on_msg, void *ctx);
void              jbn_ipc_server_destroy(jbn_ipc_server_t *srv);
int               jbn_ipc_server_fd(const jbn_ipc_server_t *srv);
int               jbn_ipc_server_accept(jbn_ipc_server_t *srv);
int               jbn_ipc_server_process(jbn_ipc_server_t *srv, int client_fd);
int               jbn_ipc_server_send(jbn_ipc_server_t *srv, int client_fd,
                                      uint32_t seq, const char *json);
int               jbn_ipc_server_broadcast(jbn_ipc_server_t *srv,
                                           const char *json);
int               jbn_ipc_server_get_client_fds(const jbn_ipc_server_t *srv,
                                                 int *fds, int max);

/* Client (hook/app side) */
jbn_ipc_client_t *jbn_ipc_client_create(const char *sock_path);
void              jbn_ipc_client_destroy(jbn_ipc_client_t *cli);
int               jbn_ipc_client_fd(const jbn_ipc_client_t *cli);
int               jbn_ipc_client_connect(jbn_ipc_client_t *cli);
int               jbn_ipc_client_send(jbn_ipc_client_t *cli,
                                      uint32_t seq, const char *json);
int               jbn_ipc_client_recv(jbn_ipc_client_t *cli,
                                      jbn_ipc_msg_t *msg);
void              jbn_ipc_msg_free(jbn_ipc_msg_t *msg);

#endif
