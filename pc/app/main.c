/*
 * JBN PC Companion App
 *
 * Terminal-based management interface for JBN on desktop (Windows/macOS/Linux).
 * Connects to jbn-daemon via IPC and provides network status, session browsing,
 * diagnostics, and configuration.
 *
 * Usage: jbn-pc [--daemon] [--sock <path>]
 *   --daemon   Start jbn-daemon in the background before connecting
 *   --sock     Override IPC socket path (Unix) or port (TCP)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <errno.h>
#include <ctype.h>
#include <time.h>

#include <jansson.h>

#include "jbn/platform.h"
#include "jbn/config.h"
#include "jbn/protocol.h"
#include "jbn/relay.h"
#include "jbn/ipc.h"
#include "jbn/identity.h"

/* -------------------------------------------------------------------------- */
/* Constants                                                                  */
/* -------------------------------------------------------------------------- */

#define APP_VERSION         "0.1.0"
#define REFRESH_INTERVAL_MS 5000
#define IPC_RECV_TIMEOUT_MS 2000
#define MAX_CMD_LEN         256
#define MAX_RESPONSE_LEN    JBN_IPC_MAX_MSG_SIZE

/* -------------------------------------------------------------------------- */
/* ANSI color support                                                         */
/* -------------------------------------------------------------------------- */

static int g_color_enabled = 1;

#define CLR_RESET   "\033[0m"
#define CLR_BOLD    "\033[1m"
#define CLR_RED     "\033[31m"
#define CLR_GREEN   "\033[32m"
#define CLR_YELLOW  "\033[33m"
#define CLR_CYAN    "\033[36m"
#define CLR_DIM     "\033[2m"

static const char *c_reset(void)  { return g_color_enabled ? CLR_RESET  : ""; }
static const char *c_bold(void)   { return g_color_enabled ? CLR_BOLD   : ""; }
static const char *c_red(void)    { return g_color_enabled ? CLR_RED    : ""; }
static const char *c_green(void)  { return g_color_enabled ? CLR_GREEN  : ""; }
static const char *c_yellow(void) { return g_color_enabled ? CLR_YELLOW : ""; }
static const char *c_cyan(void)   { return g_color_enabled ? CLR_CYAN   : ""; }
static const char *c_dim(void)    { return g_color_enabled ? CLR_DIM    : ""; }

static void detect_color_support(void)
{
#ifdef JBN_PLATFORM_WINDOWS
    /*
     * Windows 10+ supports ANSI if ENABLE_VIRTUAL_TERMINAL_PROCESSING is set.
     * Try to enable it; fall back to no color if it fails.
     */
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (h == INVALID_HANDLE_VALUE || !GetConsoleMode(h, &mode)) {
        g_color_enabled = 0;
        return;
    }
    if (!(mode & 0x0004 /* ENABLE_VIRTUAL_TERMINAL_PROCESSING */)) {
        if (!SetConsoleMode(h, mode | 0x0004)) {
            g_color_enabled = 0;
            return;
        }
    }
#else
    /* On POSIX, disable color if stdout is not a tty or TERM is dumb. */
    if (!isatty(STDOUT_FILENO)) {
        g_color_enabled = 0;
        return;
    }
    const char *term = getenv("TERM");
    if (term && strcmp(term, "dumb") == 0)
        g_color_enabled = 0;
#endif
}

/* -------------------------------------------------------------------------- */
/* Globals                                                                    */
/* -------------------------------------------------------------------------- */

static volatile int g_running = 1;
static jbn_ipc_client_t *g_ipc = NULL;
static uint32_t g_seq = 1;
static int g_voice_enabled = 0;

/* Cached identity fingerprint (populated at startup) */
static char g_fingerprint[128] = "unknown";

#ifdef JBN_PLATFORM_WINDOWS
static HANDLE g_daemon_process = NULL;
#else
static pid_t g_daemon_pid = 0;
#endif

/* -------------------------------------------------------------------------- */
/* Signal handling                                                            */
/* -------------------------------------------------------------------------- */

static void signal_handler(int sig)
{
    (void)sig;
    g_running = 0;
}

static void install_signals(void)
{
    signal(SIGINT,  signal_handler);
    signal(SIGTERM, signal_handler);
#ifndef JBN_PLATFORM_WINDOWS
    signal(SIGPIPE, SIG_IGN);
#endif
}

/* -------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* -------------------------------------------------------------------------- */

static void trim(char *s)
{
    /* leading */
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s)
        memmove(s, p, strlen(p) + 1);

    /* trailing */
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1]))
        s[--len] = '\0';
}

/*
 * Send an IPC request and wait for the response.
 * Returns 0 on success, -1 on failure.  On success *out contains the
 * response message; caller must free with jbn_ipc_msg_free().
 */
static int ipc_request(const char *json, jbn_ipc_msg_t *out)
{
    if (!g_ipc) return -1;

    uint32_t seq = g_seq++;
    if (jbn_ipc_client_send(g_ipc, seq, json) != 0)
        return -1;

    /*
     * Spin on recv until we get the matching seq or time out.
     * Async events (seq==0) are silently discarded here; a full
     * implementation would route them to an event handler.
     */
    uint64_t deadline = jbn_platform_time_ms() + IPC_RECV_TIMEOUT_MS;
    while (jbn_platform_time_ms() < deadline) {
        jbn_ipc_msg_t msg;
        int rc = jbn_ipc_client_recv(g_ipc, &msg);
        if (rc < 0)
            return -1;
        if (rc == 0)
            continue; /* nothing yet */

        if (msg.seq == seq) {
            *out = msg;
            return 0;
        }
        /* Not our seq -- discard */
        jbn_ipc_msg_free(&msg);
    }

    return -1; /* timeout */
}

/*
 * Send an IPC request and parse the JSON response.
 * Returns a jansson json_t* (caller must json_decref) or NULL on failure.
 */
static json_t *ipc_request_json(const char *req)
{
    jbn_ipc_msg_t rsp;
    if (ipc_request(req, &rsp) != 0)
        return NULL;

    json_error_t err;
    json_t *root = json_loads(rsp.json, 0, &err);
    jbn_ipc_msg_free(&rsp);

    if (!root) {
        fprintf(stderr, "  %s[!] JSON parse error: %s%s\n",
                c_red(), err.text, c_reset());
        return NULL;
    }

    /* Check for error responses from the daemon */
    json_t *jerr = json_object_get(root, "error");
    if (jerr && json_is_string(jerr)) {
        fprintf(stderr, "  %s[!] Daemon error: %s%s\n",
                c_red(), json_string_value(jerr), c_reset());
        json_decref(root);
        return NULL;
    }

    return root;
}

static const char *json_get_str(const json_t *obj, const char *key,
                                const char *fallback)
{
    json_t *v = json_object_get(obj, key);
    if (v && json_is_string(v))
        return json_string_value(v);
    return fallback;
}

static json_int_t json_get_int(const json_t *obj, const char *key,
                               json_int_t fallback)
{
    json_t *v = json_object_get(obj, key);
    if (v && json_is_integer(v))
        return json_integer_value(v);
    return fallback;
}

static double json_get_real(const json_t *obj, const char *key,
                            double fallback)
{
    json_t *v = json_object_get(obj, key);
    if (v && json_is_number(v))
        return json_number_value(v);
    return fallback;
}

static int json_get_bool(const json_t *obj, const char *key, int fallback)
{
    json_t *v = json_object_get(obj, key);
    if (v) {
        if (json_is_boolean(v))
            return json_is_true(v) ? 1 : 0;
        if (json_is_integer(v))
            return json_integer_value(v) ? 1 : 0;
    }
    return fallback;
}

/* Format seconds into a human-readable uptime string */
static void format_uptime(json_int_t seconds, char *buf, size_t buf_len)
{
    json_int_t d = seconds / 86400;
    json_int_t h = (seconds % 86400) / 3600;
    json_int_t m = (seconds % 3600) / 60;
    json_int_t s = seconds % 60;

    if (d > 0)
        snprintf(buf, buf_len, "%lldd %lldh %lldm",
                 (long long)d, (long long)h, (long long)m);
    else if (h > 0)
        snprintf(buf, buf_len, "%lldh %lldm %llds",
                 (long long)h, (long long)m, (long long)s);
    else if (m > 0)
        snprintf(buf, buf_len, "%lldm %llds", (long long)m, (long long)s);
    else
        snprintf(buf, buf_len, "%llds", (long long)s);
}

/* Color a NAT type string based on quality */
static void print_nat_colored(const char *nat_type)
{
    if (!nat_type || !*nat_type) {
        printf("%sunknown%s", c_yellow(), c_reset());
        return;
    }
    /* full-cone / open are good; restricted/port-restricted = warning; symmetric = bad */
    if (strstr(nat_type, "full") || strstr(nat_type, "open") ||
        strstr(nat_type, "none"))
        printf("%s%s%s", c_green(), nat_type, c_reset());
    else if (strstr(nat_type, "symmetric"))
        printf("%s%s%s", c_red(), nat_type, c_reset());
    else
        printf("%s%s%s", c_yellow(), nat_type, c_reset());
}

/* -------------------------------------------------------------------------- */
/* Daemon management                                                          */
/* -------------------------------------------------------------------------- */

static int start_daemon(void)
{
    printf("Starting jbn-daemon...\n");

#ifdef JBN_PLATFORM_WINDOWS
    STARTUPINFO si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));

    char cmd[] = "jbn-daemon.exe";
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "%sFailed to start jbn-daemon (error %lu)%s\n",
                c_red(), GetLastError(), c_reset());
        return -1;
    }
    g_daemon_process = pi.hProcess;
    CloseHandle(pi.hThread);
    printf("jbn-daemon started (PID %lu)\n", pi.dwProcessId);
#else
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return -1;
    }
    if (pid == 0) {
        /* Child: exec daemon. Try local build path first, then PATH. */
        execlp("jbn-daemon", "jbn-daemon", (char *)NULL);
        perror("exec jbn-daemon");
        _exit(127);
    }
    g_daemon_pid = pid;
    printf("jbn-daemon started (PID %d)\n", (int)pid);
#endif

    /* Give the daemon a moment to initialize its IPC listener. */
#ifdef JBN_PLATFORM_WINDOWS
    Sleep(500);
#else
    usleep(500000);
#endif
    return 0;
}

static void stop_daemon(void)
{
#ifdef JBN_PLATFORM_WINDOWS
    if (g_daemon_process) {
        TerminateProcess(g_daemon_process, 0);
        WaitForSingleObject(g_daemon_process, 3000);
        CloseHandle(g_daemon_process);
        g_daemon_process = NULL;
        printf("jbn-daemon stopped.\n");
    }
#else
    if (g_daemon_pid > 0) {
        kill(g_daemon_pid, SIGTERM);
        int status;
        waitpid(g_daemon_pid, &status, 0);
        g_daemon_pid = 0;
        printf("jbn-daemon stopped.\n");
    }
#endif
}

/* -------------------------------------------------------------------------- */
/* IPC connection                                                             */
/* -------------------------------------------------------------------------- */

static int ipc_connect(const char *sock_override)
{
    const char *path;
    char sock_path[512];

    if (sock_override) {
        path = sock_override;
    } else {
#ifdef JBN_IPC_USE_UNIX
        jbn_config_path(sock_path, sizeof(sock_path), JBN_IPC_SOCK_NAME);
        path = sock_path;
#else
        /* On Windows the IPC client internally connects to TCP loopback. */
        path = NULL;
#endif
    }

    g_ipc = jbn_ipc_client_create(path);
    if (!g_ipc) {
        fprintf(stderr, "%sFailed to create IPC client%s\n",
                c_red(), c_reset());
        return -1;
    }

    if (jbn_ipc_client_connect(g_ipc) != 0) {
        fprintf(stderr, "%sFailed to connect to jbn-daemon", c_red());
        if (path)
            fprintf(stderr, " at %s", path);
        fprintf(stderr, "%s\n", c_reset());
        jbn_ipc_client_destroy(g_ipc);
        g_ipc = NULL;
        return -1;
    }

    return 0;
}

static void ipc_disconnect(void)
{
    if (g_ipc) {
        jbn_ipc_client_destroy(g_ipc);
        g_ipc = NULL;
    }
}

/* -------------------------------------------------------------------------- */
/* Identity                                                                   */
/* -------------------------------------------------------------------------- */

static void load_identity_fingerprint(void)
{
    char id_path[512];
    jbn_config_path(id_path, sizeof(id_path), JBN_IDENTITY_NAME);

    jbn_identity_t id;
    if (jbn_identity_load(&id, id_path) == 0) {
        jbn_identity_fingerprint(id.pubkey, g_fingerprint,
                                 sizeof(g_fingerprint));
    } else {
        snprintf(g_fingerprint, sizeof(g_fingerprint), "not found");
    }
}

/* -------------------------------------------------------------------------- */
/* Commands                                                                   */
/* -------------------------------------------------------------------------- */

static void print_divider(void)
{
    printf("  %s", c_dim());
    for (int i = 0; i < 72; i++)
        putchar('-');
    printf("%s\n", c_reset());
}

static void print_header(const char *title)
{
    printf("\n  %s%s%s%s\n", c_bold(), c_cyan(), title, c_reset());
    print_divider();
}

/* --- status ----------------------------------------------------------- */

static void cmd_status(void)
{
    json_t *root = ipc_request_json("{\"cmd\":\"status\"}");
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    print_header("Network Status");

    /* DHT info */
    json_int_t good  = json_get_int(root, "dht_good_nodes", 0);
    json_int_t total = json_get_int(root, "dht_total_nodes", 0);
    printf("  DHT Nodes     : %s%lld%s good / %lld total\n",
           good > 0 ? c_green() : c_yellow(),
           (long long)good, c_reset(), (long long)total);

    /* NAT */
    const char *nat = json_get_str(root, "nat_type", "unknown");
    printf("  NAT Type      : ");
    print_nat_colored(nat);
    printf("\n");

    /* Public IP */
    const char *ip = json_get_str(root, "public_ip", NULL);
    if (ip)
        printf("  Public IP     : %s\n", ip);

    /* Peer count */
    json_int_t peers = json_get_int(root, "peer_count", 0);
    printf("  Peers         : %s%lld%s\n",
           peers > 0 ? c_green() : c_dim(),
           (long long)peers, c_reset());

    /* Room state */
    const char *room = json_get_str(root, "room_state", NULL);
    if (room) {
        const char *rc;
        if (strcmp(room, "hosting") == 0 || strcmp(room, "joined") == 0)
            rc = c_green();
        else if (strcmp(room, "idle") == 0 || strcmp(room, "none") == 0)
            rc = c_dim();
        else
            rc = c_yellow();
        printf("  Room          : %s%s%s\n", rc, room, c_reset());
    }

    /* Room ID if in a room */
    const char *room_id = json_get_str(root, "room_id", NULL);
    if (room_id)
        printf("  Room ID       : %s%s%s\n", c_dim(), room_id, c_reset());

    /* Game title if in a room */
    const char *title = json_get_str(root, "title_id", NULL);
    if (title)
        printf("  Game          : %s\n", title);

    /* Uptime */
    json_int_t uptime = json_get_int(root, "uptime_s", -1);
    if (uptime >= 0) {
        char buf[64];
        format_uptime(uptime, buf, sizeof(buf));
        printf("  Uptime        : %s\n", buf);
    }

    /* Relay */
    int relay = json_get_bool(root, "relay_enabled", 0);
    printf("  Relay         : %s%s%s\n",
           relay ? c_green() : c_dim(),
           relay ? "enabled" : "disabled",
           c_reset());

    printf("\n");
    json_decref(root);
}

/* --- games ------------------------------------------------------------ */

static void cmd_games(void)
{
    json_t *root = ipc_request_json("{\"cmd\":\"games\"}");
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    print_header("Active Games");

    json_t *games = json_object_get(root, "games");
    if (!games || !json_is_array(games) || json_array_size(games) == 0) {
        printf("  %sNo active games found.%s\n\n", c_dim(), c_reset());
        json_decref(root);
        return;
    }

    printf("  %-16s %-10s %-10s %s\n", "TITLE ID", "PLAYERS", "ROOMS", "NAME");
    print_divider();

    size_t idx;
    json_t *g;
    json_array_foreach(games, idx, g) {
        const char *tid  = json_get_str(g, "title_id", "?");
        json_int_t  pcount = json_get_int(g, "player_count", 0);
        json_int_t  rcount = json_get_int(g, "room_count", 0);
        const char *name = json_get_str(g, "name", "");

        printf("  %-16s %s%-10lld%s %-10lld %s\n",
               tid,
               pcount > 0 ? c_green() : c_dim(),
               (long long)pcount, c_reset(),
               (long long)rcount, name);
    }

    printf("\n");
    json_decref(root);
}

/* --- rooms ------------------------------------------------------------ */

static void cmd_rooms(const char *title_id)
{
    if (!title_id || !*title_id) {
        printf("  Usage: rooms <title_id>\n");
        return;
    }

    char req[256];
    snprintf(req, sizeof(req),
             "{\"cmd\":\"room_search\",\"title_id\":\"%s\"}", title_id);

    json_t *root = ipc_request_json(req);
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    print_header("Rooms");

    json_t *rooms = json_object_get(root, "rooms");
    if (!rooms || !json_is_array(rooms) || json_array_size(rooms) == 0) {
        printf("  %sNo rooms found for %s.%s\n\n",
               c_dim(), title_id, c_reset());
        json_decref(root);
        return;
    }

    printf("  %-24s %-10s %-8s %-8s %s\n",
           "ROOM ID", "HOST", "PLAYERS", "LOCKED", "PING");
    print_divider();

    size_t idx;
    json_t *r;
    json_array_foreach(rooms, idx, r) {
        const char *rid   = json_get_str(r, "room_id", "?");
        const char *host  = json_get_str(r, "host", "?");
        json_int_t  cur   = json_get_int(r, "player_count", 0);
        json_int_t  mx    = json_get_int(r, "max_players", JBN_MAX_ROOM_MEMBERS);
        int         lock  = json_get_bool(r, "password", 0);
        json_int_t  ping  = json_get_int(r, "rtt_ms", -1);

        /* Truncate IDs for display */
        char rid_short[25];
        snprintf(rid_short, sizeof(rid_short), "%.24s", rid);
        char host_short[11];
        snprintf(host_short, sizeof(host_short), "%.10s", host);

        char players[32];
        snprintf(players, sizeof(players), "%lld/%lld",
                 (long long)cur, (long long)mx);

        char ping_str[16];
        if (ping >= 0)
            snprintf(ping_str, sizeof(ping_str), "%lldms", (long long)ping);
        else
            snprintf(ping_str, sizeof(ping_str), "-");

        printf("  %-24s %-10s %s%-8s%s %-8s %s\n",
               rid_short, host_short,
               cur >= mx ? c_red() : c_green(),
               players, c_reset(),
               lock ? "yes" : "no",
               ping_str);
    }

    printf("\n");
    json_decref(root);
}

/* --- player_count ----------------------------------------------------- */

static void cmd_player_count(const char *title_id)
{
    char req[256];
    if (title_id && *title_id)
        snprintf(req, sizeof(req),
                 "{\"cmd\":\"player_count\",\"title_id\":\"%s\"}", title_id);
    else
        snprintf(req, sizeof(req), "{\"cmd\":\"player_count\"}");

    json_t *root = ipc_request_json(req);
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    print_header("Player Count");

    json_int_t total = json_get_int(root, "total", 0);
    printf("  Total online  : %s%lld%s\n",
           total > 0 ? c_green() : c_dim(),
           (long long)total, c_reset());

    json_t *per_game = json_object_get(root, "per_game");
    if (per_game && json_is_object(per_game)) {
        const char *key;
        json_t *val;
        json_object_foreach(per_game, key, val) {
            printf("  %-16s: %lld\n", key,
                   (long long)json_integer_value(val));
        }
    }

    printf("\n");
    json_decref(root);
}

/* --- nat_info --------------------------------------------------------- */

static void cmd_nat_info(void)
{
    json_t *root = ipc_request_json("{\"cmd\":\"nat_info\"}");
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    print_header("NAT Information");

    const char *nat = json_get_str(root, "nat_type", "unknown");
    printf("  Type          : ");
    print_nat_colored(nat);
    printf("\n");

    const char *ext_ip = json_get_str(root, "external_ip", NULL);
    if (ext_ip)
        printf("  External IP   : %s\n", ext_ip);

    json_int_t ext_port = json_get_int(root, "external_port", 0);
    if (ext_port > 0)
        printf("  External Port : %lld\n", (long long)ext_port);

    json_int_t mapping = json_get_int(root, "mapping_lifetime", 0);
    if (mapping > 0)
        printf("  Mapping TTL   : %llds\n", (long long)mapping);

    int hairpin = json_get_bool(root, "hairpin", -1);
    if (hairpin >= 0)
        printf("  Hairpin       : %s%s%s\n",
               hairpin ? c_green() : c_yellow(),
               hairpin ? "yes" : "no",
               c_reset());

    json_int_t last_check = json_get_int(root, "last_check_s", -1);
    if (last_check >= 0) {
        char buf[64];
        format_uptime(last_check, buf, sizeof(buf));
        printf("  Last Check    : %s ago\n", buf);
    }

    int punch_ok = json_get_bool(root, "punch_success", -1);
    if (punch_ok >= 0)
        printf("  Punch Success : %s%s%s\n",
               punch_ok ? c_green() : c_red(),
               punch_ok ? "yes" : "no",
               c_reset());

    printf("\n");
    json_decref(root);
}

/* --- peers ------------------------------------------------------------ */

static void cmd_peers(void)
{
    json_t *root = ipc_request_json("{\"cmd\":\"peers\"}");
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    print_header("Connected Peers");

    json_t *peers = json_object_get(root, "peers");
    if (!peers || !json_is_array(peers) || json_array_size(peers) == 0) {
        printf("  %sNo connected peers.%s\n\n", c_dim(), c_reset());
        json_decref(root);
        return;
    }

    printf("  %-12s %-18s %-12s %-8s %s\n",
           "PEER ID", "ADDRESS", "NAT", "RTT", "STATE");
    print_divider();

    size_t idx;
    json_t *p;
    json_array_foreach(peers, idx, p) {
        const char *pid   = json_get_str(p, "peer_id", "?");
        const char *addr  = json_get_str(p, "address", "?");
        const char *pnat  = json_get_str(p, "nat_type", "?");
        json_int_t  rtt   = json_get_int(p, "rtt_ms", -1);
        const char *state = json_get_str(p, "state", "?");
        int         relay = json_get_bool(p, "relayed", 0);

        char pid_short[13];
        snprintf(pid_short, sizeof(pid_short), "%.12s", pid);

        char rtt_str[16];
        if (rtt >= 0)
            snprintf(rtt_str, sizeof(rtt_str), "%lldms", (long long)rtt);
        else
            snprintf(rtt_str, sizeof(rtt_str), "-");

        const char *sc;
        if (strcmp(state, "connected") == 0)
            sc = c_green();
        else if (strcmp(state, "connecting") == 0)
            sc = c_yellow();
        else
            sc = c_red();

        printf("  %-12s %-18s %-12s %-8s %s%s%s%s\n",
               pid_short, addr, pnat, rtt_str,
               sc, state, c_reset(),
               relay ? " (relayed)" : "");
    }

    printf("\n");
    json_decref(root);
}

/* --- diag ------------------------------------------------------------- */

static void cmd_diag(void)
{
    json_t *root = ipc_request_json("{\"cmd\":\"diag\"}");
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    print_header("Diagnostics");

    /* Iterate all keys generically */
    const char *key;
    json_t *val;
    json_object_foreach(root, key, val) {
        if (json_is_string(val)) {
            const char *sv = json_string_value(val);
            /* Color certain known values */
            if (strcmp(sv, "ok") == 0 || strcmp(sv, "connected") == 0 ||
                strcmp(sv, "true") == 0 || strcmp(sv, "yes") == 0)
                printf("  %-20s: %s%s%s\n", key, c_green(), sv, c_reset());
            else if (strcmp(sv, "error") == 0 || strcmp(sv, "failed") == 0 ||
                     strcmp(sv, "false") == 0 || strcmp(sv, "no") == 0)
                printf("  %-20s: %s%s%s\n", key, c_red(), sv, c_reset());
            else if (strcmp(sv, "warning") == 0 || strcmp(sv, "degraded") == 0)
                printf("  %-20s: %s%s%s\n", key, c_yellow(), sv, c_reset());
            else
                printf("  %-20s: %s\n", key, sv);
        } else if (json_is_integer(val)) {
            printf("  %-20s: %lld\n", key,
                   (long long)json_integer_value(val));
        } else if (json_is_real(val)) {
            printf("  %-20s: %.2f\n", key, json_real_value(val));
        } else if (json_is_boolean(val)) {
            int b = json_is_true(val);
            printf("  %-20s: %s%s%s\n", key,
                   b ? c_green() : c_red(),
                   b ? "true" : "false",
                   c_reset());
        }
    }

    printf("\n");
    json_decref(root);
}

/* --- config ----------------------------------------------------------- */

static void cmd_config(const char *args)
{
    char req[512];

    if (!args || !*args) {
        snprintf(req, sizeof(req), "{\"cmd\":\"config\",\"action\":\"get\"}");
    } else {
        char key[64] = {0};
        char val[128] = {0};
        if (sscanf(args, "%63s %127s", key, val) < 2) {
            printf("  Usage: config [<key> <value>]\n");
            printf("  Without arguments: show current configuration.\n");
            printf("  With key/value: update a setting.\n");
            return;
        }
        snprintf(req, sizeof(req),
                 "{\"cmd\":\"config\",\"action\":\"set\","
                 "\"key\":\"%s\",\"value\":\"%s\"}", key, val);
    }

    json_t *root = ipc_request_json(req);
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    print_header("Configuration");

    const char *key;
    json_t *val;
    json_object_foreach(root, key, val) {
        if (strcmp(key, "error") == 0 || strcmp(key, "ok") == 0)
            continue;

        if (json_is_string(val))
            printf("  %-24s: %s\n", key, json_string_value(val));
        else if (json_is_integer(val))
            printf("  %-24s: %lld\n", key,
                   (long long)json_integer_value(val));
        else if (json_is_boolean(val))
            printf("  %-24s: %s\n", key,
                   json_is_true(val) ? "true" : "false");
        else if (json_is_real(val))
            printf("  %-24s: %.2f\n", key, json_real_value(val));
    }

    /* If this was a set operation, show confirmation */
    if (args && *args) {
        int ok = json_get_bool(root, "ok", 0);
        if (ok)
            printf("\n  %sSetting updated.%s\n", c_green(), c_reset());
        else
            printf("\n  %sFailed to update setting.%s\n",
                   c_red(), c_reset());
    }

    printf("\n");
    json_decref(root);
}

/* --- create ----------------------------------------------------------- */

static void cmd_create(const char *args)
{
    if (!args || !*args) {
        printf("  Usage: create <title_id> [password]\n");
        printf("  Example: create CUSA03171\n");
        printf("  Example: create CUSA03171 mysecret\n");
        return;
    }

    char title_id[64] = {0};
    char password[64]  = {0};
    sscanf(args, "%63s %63s", title_id, password);

    char req[512];
    if (password[0]) {
        snprintf(req, sizeof(req),
                 "{\"cmd\":\"room_create\",\"title_id\":\"%s\","
                 "\"password\":\"%s\"}", title_id, password);
    } else {
        snprintf(req, sizeof(req),
                 "{\"cmd\":\"room_create\",\"title_id\":\"%s\"}", title_id);
    }

    json_t *root = ipc_request_json(req);
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    const char *room_id = json_get_str(root, "room_id", NULL);
    if (room_id) {
        printf("  %sRoom created successfully.%s\n", c_green(), c_reset());
        printf("  Room ID : %s\n", room_id);
        printf("  Game    : %s\n", title_id);
        if (password[0])
            printf("  Password: %s(set)%s\n", c_dim(), c_reset());
        printf("  You are the host.\n\n");
    } else {
        printf("  %s[!] Failed to create room.%s\n\n", c_red(), c_reset());
    }

    json_decref(root);
}

/* --- join ------------------------------------------------------------- */

static void cmd_join(const char *args)
{
    if (!args || !*args) {
        printf("  Usage: join <room_id> [password]\n");
        return;
    }

    char room_id[64]  = {0};
    char password[64]  = {0};
    sscanf(args, "%63s %63s", room_id, password);

    char req[512];
    if (password[0]) {
        snprintf(req, sizeof(req),
                 "{\"cmd\":\"room_join\",\"room_id\":\"%s\","
                 "\"password\":\"%s\"}", room_id, password);
    } else {
        snprintf(req, sizeof(req),
                 "{\"cmd\":\"room_join\",\"room_id\":\"%s\"}", room_id);
    }

    json_t *root = ipc_request_json(req);
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    int ok = json_get_bool(root, "ok", 0);
    if (ok) {
        const char *host = json_get_str(root, "host", "?");
        json_int_t  cur  = json_get_int(root, "player_count", 0);
        json_int_t  mx   = json_get_int(root, "max_players",
                                         JBN_MAX_ROOM_MEMBERS);

        printf("  %sJoined room successfully.%s\n", c_green(), c_reset());
        printf("  Room ID : %s\n", room_id);
        printf("  Host    : %s\n", host);
        printf("  Players : %lld/%lld\n\n",
               (long long)cur, (long long)mx);
    } else {
        const char *reason = json_get_str(root, "reason", "unknown");
        printf("  %s[!] Failed to join: %s%s\n\n",
               c_red(), reason, c_reset());
    }

    json_decref(root);
}

/* --- leave ------------------------------------------------------------ */

static void cmd_leave(void)
{
    json_t *root = ipc_request_json("{\"cmd\":\"room_leave\"}");
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    int ok = json_get_bool(root, "ok", 0);
    if (ok)
        printf("  %sLeft room.%s\n\n", c_green(), c_reset());
    else
        printf("  %s[!] Not in a room.%s\n\n", c_yellow(), c_reset());

    json_decref(root);
}

/* --- kick ------------------------------------------------------------- */

static void cmd_kick(const char *args)
{
    if (!args || !*args) {
        printf("  Usage: kick <peer_id>\n");
        printf("  Only the room host can kick peers.\n");
        return;
    }

    char peer_id[64] = {0};
    sscanf(args, "%63s", peer_id);

    char req[256];
    snprintf(req, sizeof(req),
             "{\"cmd\":\"kick\",\"peer_id\":\"%s\"}", peer_id);

    json_t *root = ipc_request_json(req);
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    int ok = json_get_bool(root, "ok", 0);
    if (ok)
        printf("  %sPeer %s kicked.%s\n\n", c_green(), peer_id, c_reset());
    else {
        const char *reason = json_get_str(root, "reason",
                                           "you are not the host");
        printf("  %s[!] Kick failed: %s%s\n\n",
               c_red(), reason, c_reset());
    }

    json_decref(root);
}

/* --- voice ------------------------------------------------------------ */

static void cmd_voice(const char *args)
{
    if (!args || !*args) {
        printf("  Voice PTT: %s%s%s\n",
               g_voice_enabled ? c_green() : c_dim(),
               g_voice_enabled ? "on" : "off",
               c_reset());
        printf("  Usage: voice on|off\n");
        return;
    }

    int enable = -1;
    if (strcmp(args, "on") == 0 || strcmp(args, "1") == 0)
        enable = 1;
    else if (strcmp(args, "off") == 0 || strcmp(args, "0") == 0)
        enable = 0;
    else {
        printf("  Usage: voice on|off\n");
        return;
    }

    char req[128];
    snprintf(req, sizeof(req),
             "{\"cmd\":\"voice\",\"enabled\":%s}",
             enable ? "true" : "false");

    json_t *root = ipc_request_json(req);
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    g_voice_enabled = enable;
    printf("  Voice PTT: %s%s%s\n\n",
           enable ? c_green() : c_dim(),
           enable ? "on" : "off",
           c_reset());

    json_decref(root);
}

/* --- relay status ----------------------------------------------------- */

static void cmd_relay_status(void)
{
    json_t *root = ipc_request_json("{\"cmd\":\"relay_status\"}");
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    print_header("Relay Status");

    int enabled = json_get_bool(root, "server_enabled", 0);
    printf("  Relay Server  : %s%s%s\n",
           enabled ? c_green() : c_dim(),
           enabled ? "enabled" : "disabled",
           c_reset());

    json_int_t sessions = json_get_int(root, "active_sessions", 0);
    printf("  Sessions      : %lld / %d\n",
           (long long)sessions, JBN_RELAY_MAX_SESSIONS);

    json_int_t clients = json_get_int(root, "client_connections", 0);
    printf("  Client Conns  : %lld / %d\n",
           (long long)clients, JBN_RELAY_MAX_CLIENTS);

    double bw = json_get_real(root, "bandwidth_bps", 0);
    if (bw > 1024)
        printf("  Bandwidth     : %.1f KB/s\n", bw / 1024.0);
    else
        printf("  Bandwidth     : %.0f B/s\n", bw);

    json_int_t bw_cap = json_get_int(root, "bw_cap", JBN_NAT_RELAY_BW_CAP);
    printf("  BW Cap/Sess   : %lld B/s (%.1f KB/s)\n",
           (long long)bw_cap, (double)bw_cap / 1024.0);

    json_int_t candidates = json_get_int(root, "dht_candidates", 0);
    printf("  DHT Relays    : %lld known\n", (long long)candidates);

    /* Show individual relay sessions if present */
    json_t *sess_arr = json_object_get(root, "sessions");
    if (sess_arr && json_is_array(sess_arr) && json_array_size(sess_arr) > 0) {
        printf("\n  %-20s %-16s %-12s\n", "TOKEN", "PEER", "BYTES FWD");
        print_divider();

        size_t idx;
        json_t *s;
        json_array_foreach(sess_arr, idx, s) {
            const char *tok  = json_get_str(s, "token", "?");
            const char *peer = json_get_str(s, "peer", "?");
            json_int_t  fwd  = json_get_int(s, "bytes_forwarded", 0);

            char fwd_str[32];
            if (fwd > 1048576)
                snprintf(fwd_str, sizeof(fwd_str), "%.1f MB",
                         (double)fwd / 1048576.0);
            else if (fwd > 1024)
                snprintf(fwd_str, sizeof(fwd_str), "%.1f KB",
                         (double)fwd / 1024.0);
            else
                snprintf(fwd_str, sizeof(fwd_str), "%lld B", (long long)fwd);

            printf("  %-20s %-16s %-12s\n", tok, peer, fwd_str);
        }
    }

    printf("\n");
    json_decref(root);
}

/* --- modules list ----------------------------------------------------- */

static void cmd_modules_list(void)
{
    json_t *root = ipc_request_json("{\"cmd\":\"modules_list\"}");
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    print_header("Installed Modules");

    json_t *mods = json_object_get(root, "modules");
    if (!mods || !json_is_array(mods) || json_array_size(mods) == 0) {
        printf("  %sNo modules installed.%s\n\n", c_dim(), c_reset());
        json_decref(root);
        return;
    }

    printf("  %-16s %-10s %-10s %s\n",
           "TITLE ID", "VERSION", "SIZE", "STATUS");
    print_divider();

    size_t idx;
    json_t *m;
    json_array_foreach(mods, idx, m) {
        const char *tid  = json_get_str(m, "title_id", "?");
        const char *ver  = json_get_str(m, "version", "?");
        json_int_t  sz   = json_get_int(m, "size", 0);
        const char *stat = json_get_str(m, "status", "ok");
        int         ann  = json_get_bool(m, "announced", 0);

        char sz_str[16];
        if (sz > 1024)
            snprintf(sz_str, sizeof(sz_str), "%.1f KB", (double)sz / 1024.0);
        else
            snprintf(sz_str, sizeof(sz_str), "%lld B", (long long)sz);

        const char *sc;
        if (strcmp(stat, "ok") == 0 || strcmp(stat, "active") == 0)
            sc = c_green();
        else if (strcmp(stat, "error") == 0 || strcmp(stat, "invalid") == 0)
            sc = c_red();
        else
            sc = c_yellow();

        printf("  %-16s %-10s %-10s %s%s%s%s\n",
               tid, ver, sz_str, sc, stat, c_reset(),
               ann ? " (seeding)" : "");
    }

    printf("\n");
    json_decref(root);
}

/* --- modules search --------------------------------------------------- */

static void cmd_modules_search(const char *title_id)
{
    if (!title_id || !*title_id) {
        printf("  Usage: modules search <title_id>\n");
        return;
    }

    char req[256];
    snprintf(req, sizeof(req),
             "{\"cmd\":\"modules_search\",\"title_id\":\"%s\"}", title_id);

    json_t *root = ipc_request_json(req);
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    print_header("Module Search Results");

    json_t *results = json_object_get(root, "results");
    if (!results || !json_is_array(results) ||
        json_array_size(results) == 0) {
        printf("  %sNo modules found for %s.%s\n",
               c_dim(), title_id, c_reset());
        printf("  Modules are distributed via DHT; more peers = more results.\n\n");
        json_decref(root);
        return;
    }

    printf("  %-16s %-10s %-10s %-16s\n",
           "TITLE ID", "VERSION", "SIZE", "PEER");
    print_divider();

    size_t idx;
    json_t *r;
    json_array_foreach(results, idx, r) {
        const char *tid  = json_get_str(r, "title_id", "?");
        const char *ver  = json_get_str(r, "version", "?");
        json_int_t  sz   = json_get_int(r, "size", 0);
        const char *peer = json_get_str(r, "peer", "?");

        char sz_str[16];
        if (sz > 1024)
            snprintf(sz_str, sizeof(sz_str), "%.1f KB", (double)sz / 1024.0);
        else
            snprintf(sz_str, sizeof(sz_str), "%lld B", (long long)sz);

        char peer_short[17];
        snprintf(peer_short, sizeof(peer_short), "%.16s", peer);

        printf("  %-16s %-10s %-10s %-16s\n",
               tid, ver, sz_str, peer_short);
    }

    printf("\n  Use 'modules install %s' to download.\n\n", title_id);
    json_decref(root);
}

/* --- modules install -------------------------------------------------- */

static void cmd_modules_install(const char *title_id)
{
    if (!title_id || !*title_id) {
        printf("  Usage: modules install <title_id>\n");
        return;
    }

    printf("  Searching for module %s...\n", title_id);

    char req[256];
    snprintf(req, sizeof(req),
             "{\"cmd\":\"modules_install\",\"title_id\":\"%s\"}", title_id);

    json_t *root = ipc_request_json(req);
    if (!root) {
        printf("  %s[!] No response from daemon.%s\n", c_red(), c_reset());
        return;
    }

    int ok = json_get_bool(root, "ok", 0);
    if (ok) {
        const char *ver  = json_get_str(root, "version", "?");
        const char *path = json_get_str(root, "path", "?");
        printf("  %sModule installed successfully.%s\n",
               c_green(), c_reset());
        printf("  Title   : %s\n", title_id);
        printf("  Version : %s\n", ver);
        printf("  Path    : %s\n\n", path);
    } else {
        const char *reason = json_get_str(root, "reason", "unknown");

        if (strstr(reason, "progress") || strstr(reason, "started")) {
            printf("  %sDownload in progress...%s\n",
                   c_yellow(), c_reset());
            printf("  The daemon will download and verify the module.\n");
            printf("  Run 'modules list' to check status.\n\n");
        } else {
            printf("  %s[!] Install failed: %s%s\n\n",
                   c_red(), reason, c_reset());
        }
    }

    json_decref(root);
}

/* --- help ------------------------------------------------------------- */

static void cmd_help(void)
{
    print_header("Commands");

    printf("  %s%sSession%s\n", c_bold(), c_cyan(), c_reset());
    printf("    status                  Network status (DHT, NAT, peers, room)\n");
    printf("    games                   List games with active player counts\n");
    printf("    rooms <title_id>        List rooms for a game\n");
    printf("    players [title_id]      Show online player count\n");
    printf("    peers                   List connected peers with RTT\n");
    printf("\n");

    printf("  %s%sRoom Management%s\n", c_bold(), c_cyan(), c_reset());
    printf("    create <title_id> [pw]  Create a room (become host)\n");
    printf("    join <room_id> [pw]     Join a specific room\n");
    printf("    leave                   Leave the current room\n");
    printf("    kick <peer_id>          Kick a peer (host only)\n");
    printf("\n");

    printf("  %s%sVoice & Network%s\n", c_bold(), c_cyan(), c_reset());
    printf("    voice on|off            Toggle voice push-to-talk\n");
    printf("    relay status            Show relay connection info\n");
    printf("    nat                     Detailed NAT information\n");
    printf("\n");

    printf("  %s%sModules%s\n", c_bold(), c_cyan(), c_reset());
    printf("    modules list            List installed game modules\n");
    printf("    modules search <game>   Search DHT for available modules\n");
    printf("    modules install <game>  Download and install a module\n");
    printf("\n");

    printf("  %s%sSystem%s\n", c_bold(), c_cyan(), c_reset());
    printf("    diag                    Run diagnostics\n");
    printf("    config [key val]        Show or edit daemon configuration\n");
    printf("    help                    Show this help\n");
    printf("    quit                    Exit\n");
    printf("\n");
}

/* -------------------------------------------------------------------------- */
/* Command dispatch                                                           */
/* -------------------------------------------------------------------------- */

static void dispatch(const char *line)
{
    char cmd[MAX_CMD_LEN];
    strncpy(cmd, line, sizeof(cmd) - 1);
    cmd[sizeof(cmd) - 1] = '\0';
    trim(cmd);

    if (cmd[0] == '\0')
        return;

    /* Split into command and arguments */
    char *args = cmd;
    while (*args && !isspace((unsigned char)*args)) args++;
    if (*args) {
        *args = '\0';
        args++;
        while (*args && isspace((unsigned char)*args)) args++;
    }

    if (strcmp(cmd, "status") == 0) {
        cmd_status();
    } else if (strcmp(cmd, "games") == 0) {
        cmd_games();
    } else if (strcmp(cmd, "rooms") == 0) {
        cmd_rooms(args);
    } else if (strcmp(cmd, "players") == 0) {
        cmd_player_count(*args ? args : NULL);
    } else if (strcmp(cmd, "peers") == 0) {
        cmd_peers();
    } else if (strcmp(cmd, "nat") == 0) {
        cmd_nat_info();
    } else if (strcmp(cmd, "diag") == 0) {
        cmd_diag();
    } else if (strcmp(cmd, "config") == 0) {
        cmd_config(*args ? args : NULL);
    } else if (strcmp(cmd, "create") == 0) {
        cmd_create(*args ? args : NULL);
    } else if (strcmp(cmd, "join") == 0) {
        cmd_join(*args ? args : NULL);
    } else if (strcmp(cmd, "leave") == 0) {
        cmd_leave();
    } else if (strcmp(cmd, "kick") == 0) {
        cmd_kick(*args ? args : NULL);
    } else if (strcmp(cmd, "voice") == 0) {
        cmd_voice(*args ? args : NULL);
    } else if (strcmp(cmd, "relay") == 0) {
        /* "relay status" or just "relay" */
        if (*args && strcmp(args, "status") == 0)
            cmd_relay_status();
        else
            cmd_relay_status();  /* default sub-command */
    } else if (strcmp(cmd, "modules") == 0) {
        /* Sub-command dispatch: list, search, install */
        if (!*args || strcmp(args, "list") == 0) {
            cmd_modules_list();
        } else {
            /* Split sub-command from its argument */
            char subcmd[32] = {0};
            char *subarg = args;
            {
                char *sp = subarg;
                while (*sp && !isspace((unsigned char)*sp)) sp++;
                size_t sclen = (size_t)(sp - subarg);
                if (sclen >= sizeof(subcmd)) sclen = sizeof(subcmd) - 1;
                memcpy(subcmd, subarg, sclen);
                subcmd[sclen] = '\0';
                subarg = sp;
                while (*subarg && isspace((unsigned char)*subarg)) subarg++;
            }

            if (strcmp(subcmd, "list") == 0)
                cmd_modules_list();
            else if (strcmp(subcmd, "search") == 0)
                cmd_modules_search(*subarg ? subarg : NULL);
            else if (strcmp(subcmd, "install") == 0)
                cmd_modules_install(*subarg ? subarg : NULL);
            else
                printf("  Unknown modules sub-command: %s\n"
                       "  Try: modules list|search|install\n", subcmd);
        }
    } else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
        cmd_help();
    } else if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) {
        g_running = 0;
    } else {
        printf("  %sUnknown command:%s %s %s(type 'help' for commands)%s\n",
               c_yellow(), c_reset(), cmd, c_dim(), c_reset());
    }
}

/* -------------------------------------------------------------------------- */
/* Non-blocking stdin polling                                                 */
/* -------------------------------------------------------------------------- */

#ifdef JBN_PLATFORM_WINDOWS

static int stdin_has_input(void)
{
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD events = 0;
    if (!GetNumberOfConsoleInputEvents(h, &events))
        return 0;
    if (events == 0)
        return 0;

    INPUT_RECORD rec;
    DWORD read;
    while (PeekConsoleInput(h, &rec, 1, &read) && read > 0) {
        if (rec.EventType == KEY_EVENT && rec.Event.KeyEvent.bKeyDown &&
            rec.Event.KeyEvent.uChar.AsciiChar != 0)
            return 1;
        /* Discard non-key events */
        ReadConsoleInput(h, &rec, 1, &read);
    }
    return 0;
}

#else /* POSIX */

#include <sys/select.h>

static int stdin_has_input(void)
{
    struct timeval tv = {0, 0};
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    return select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0;
}

#endif

/* -------------------------------------------------------------------------- */
/* Auto-refresh: periodic status display                                      */
/* -------------------------------------------------------------------------- */

static void auto_refresh(void)
{
    json_t *root = ipc_request_json("{\"cmd\":\"status\"}");
    if (!root)
        return;

    /* Build a compact one-line summary */
    json_int_t dht_good = json_get_int(root, "dht_good_nodes", 0);
    const char *nat     = json_get_str(root, "nat_type", "?");
    json_int_t peers    = json_get_int(root, "peer_count", 0);
    const char *room    = json_get_str(root, "room_state", "idle");
    const char *title   = json_get_str(root, "title_id", NULL);

    /* Clear line, print compact status bar */
    printf("\r\033[K  %s[%s", c_dim(), c_reset());

    /* DHT */
    printf(" DHT:%s%lld%s",
           dht_good > 0 ? c_green() : c_yellow(),
           (long long)dht_good, c_reset());

    /* NAT */
    printf("  NAT:");
    print_nat_colored(nat);

    /* Peers */
    printf("  Peers:%s%lld%s",
           peers > 0 ? c_green() : c_dim(),
           (long long)peers, c_reset());

    /* Room */
    if (strcmp(room, "idle") != 0 && strcmp(room, "none") != 0) {
        printf("  Room:%s%s%s", c_green(), room, c_reset());
        if (title)
            printf("(%s)", title);
    }

    /* Voice */
    if (g_voice_enabled)
        printf("  %sVoice:ON%s", c_green(), c_reset());

    printf(" %s]%s\n", c_dim(), c_reset());

    json_decref(root);
}

/* -------------------------------------------------------------------------- */
/* Banner                                                                     */
/* -------------------------------------------------------------------------- */

static void print_banner(void)
{
    printf("\n");
    printf("  %s%s", c_bold(), c_cyan());
    printf("     _ ____  _   _ \n");
    printf("    | | __ )| \\ | |\n");
    printf("    | |  _ \\|  \\| |\n");
    printf(" _  | | |_) | |\\  |\n");
    printf("| |_| |____/|_| \\_|\n");
    printf("%s\n", c_reset());

    printf("  %s%sJBN PC Companion%s v%s\n", c_bold(), c_cyan(),
           c_reset(), APP_VERSION);
    printf("  Decentralized multiplayer network\n");

    print_divider();

    printf("  Platform    : %s%s%s\n", c_green(), JBN_PLATFORM_NAME,
           c_reset());
    printf("  Protocol    : v%d\n", JBN_PROTO_VERSION);
    printf("  DHT Port    : %d\n", JBN_DHT_PORT);
    printf("  P2P Port    : %d\n", JBN_P2P_PORT);
    printf("  Max Room    : %d players\n", JBN_MAX_ROOM_MEMBERS);
    printf("  Identity    : %s%s%s\n", c_dim(), g_fingerprint, c_reset());

    print_divider();

    printf("  Type %s'help'%s for commands, %s'quit'%s to exit.\n\n",
           c_bold(), c_reset(), c_bold(), c_reset());
}

/* -------------------------------------------------------------------------- */
/* Argument parsing                                                           */
/* -------------------------------------------------------------------------- */

typedef struct app_opts {
    int         start_daemon;
    const char *sock_path;
} app_opts_t;

static void parse_args(int argc, char **argv, app_opts_t *opts)
{
    memset(opts, 0, sizeof(*opts));

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--daemon") == 0 || strcmp(argv[i], "-d") == 0) {
            opts->start_daemon = 1;
        } else if ((strcmp(argv[i], "--sock") == 0 ||
                    strcmp(argv[i], "-s") == 0) && i + 1 < argc) {
            opts->sock_path = argv[++i];
        } else if (strcmp(argv[i], "--no-color") == 0) {
            g_color_enabled = 0;
        } else if (strcmp(argv[i], "--help") == 0 ||
                   strcmp(argv[i], "-h") == 0) {
            printf("Usage: jbn-pc [--daemon] [--sock <path>] [--no-color]\n");
            printf("  --daemon, -d   Start jbn-daemon in background\n");
            printf("  --sock, -s     IPC socket path override\n");
            printf("  --no-color     Disable colored output\n");
            printf("  --help, -h     Show this help\n");
            printf("  --version      Show version\n");
            exit(0);
        } else if (strcmp(argv[i], "--version") == 0) {
            printf("jbn-pc %s (protocol v%d, %s)\n",
                   APP_VERSION, JBN_PROTO_VERSION, JBN_PLATFORM_NAME);
            exit(0);
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            exit(1);
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Main                                                                       */
/* -------------------------------------------------------------------------- */

int main(int argc, char **argv)
{
    app_opts_t opts;
    parse_args(argc, argv, &opts);

    detect_color_support();

    install_signals();

    if (jbn_net_init() != 0) {
        fprintf(stderr, "Failed to initialize network\n");
        return 1;
    }

    /* Ensure the data directory exists. */
    const char *data_dir = jbn_platform_data_dir();
    if (data_dir)
        jbn_platform_mkdir(data_dir);

    /* Load identity fingerprint for the banner. */
    load_identity_fingerprint();

    /* Optionally start the daemon. */
    if (opts.start_daemon) {
        if (start_daemon() != 0) {
            jbn_net_cleanup();
            return 1;
        }
    }

    /* Connect to daemon via IPC. */
    int retries = opts.start_daemon ? 5 : 1;
    int connected = 0;
    for (int i = 0; i < retries; i++) {
        if (ipc_connect(opts.sock_path) == 0) {
            connected = 1;
            break;
        }
        if (i + 1 < retries) {
            printf("  Retrying connection (%d/%d)...\n", i + 2, retries);
#ifdef JBN_PLATFORM_WINDOWS
            Sleep(1000);
#else
            usleep(1000000);
#endif
        }
    }

    if (!connected) {
        fprintf(stderr, "%sCould not connect to jbn-daemon. "
                "Is it running? Use --daemon to start it.%s\n",
                c_red(), c_reset());
        if (opts.start_daemon)
            stop_daemon();
        jbn_net_cleanup();
        return 1;
    }

    print_banner();

    /* Show initial status. */
    cmd_status();

    /* Main loop: poll stdin for commands, auto-refresh periodically. */
    uint64_t last_refresh = jbn_platform_time_ms();
    char line[MAX_CMD_LEN];

    while (g_running) {
        /* Print prompt */
        printf("%sjbn>%s ", c_bold(), c_reset());
        fflush(stdout);

        /*
         * We want to both:
         *   1. Wait for user input
         *   2. Auto-refresh status every REFRESH_INTERVAL_MS
         *
         * On POSIX we poll stdin with a timeout. On Windows we check
         * console events in a loop. Either way, if no input arrives
         * within the refresh interval we print a status update and
         * re-print the prompt.
         */
        int got_input = 0;
        while (g_running && !got_input) {
            uint64_t now = jbn_platform_time_ms();

            if (stdin_has_input()) {
                if (fgets(line, sizeof(line), stdin) == NULL) {
                    g_running = 0;
                    break;
                }
                got_input = 1;
                last_refresh = now; /* Reset timer on user activity */
            } else {
                /* Check if it is time to refresh. */
                if (now - last_refresh >= REFRESH_INTERVAL_MS) {
                    auto_refresh();
                    last_refresh = now;
                    /* Reprint prompt since refresh printed a line */
                    printf("%sjbn>%s ", c_bold(), c_reset());
                    fflush(stdout);
                }
                /* Small sleep to avoid busy-waiting. */
#ifdef JBN_PLATFORM_WINDOWS
                Sleep(50);
#else
                usleep(50000);
#endif
            }
        }

        if (got_input)
            dispatch(line);
    }

    printf("\n%sShutting down...%s\n", c_dim(), c_reset());

    ipc_disconnect();

    if (opts.start_daemon)
        stop_daemon();

    jbn_net_cleanup();
    return 0;
}
