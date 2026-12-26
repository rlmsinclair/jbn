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

#include "jbn/platform.h"
#include "jbn/config.h"
#include "jbn/ipc.h"

/* -------------------------------------------------------------------------- */
/* Constants                                                                  */
/* -------------------------------------------------------------------------- */

#define APP_VERSION         "0.1.0"
#define REFRESH_INTERVAL_MS 5000
#define IPC_RECV_TIMEOUT_MS 2000
#define MAX_CMD_LEN         256
#define MAX_RESPONSE_LEN    JBN_IPC_MAX_MSG_SIZE

/* -------------------------------------------------------------------------- */
/* Globals                                                                    */
/* -------------------------------------------------------------------------- */

static volatile int g_running = 1;
static jbn_ipc_client_t *g_ipc = NULL;
static uint32_t g_seq = 1;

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
        fprintf(stderr, "Failed to start jbn-daemon (error %lu)\n",
                GetLastError());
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
        fprintf(stderr, "Failed to create IPC client\n");
        return -1;
    }

    if (jbn_ipc_client_connect(g_ipc) != 0) {
        fprintf(stderr, "Failed to connect to jbn-daemon");
        if (path)
            fprintf(stderr, " at %s", path);
        fprintf(stderr, "\n");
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
/* Commands                                                                   */
/* -------------------------------------------------------------------------- */

static void print_divider(void)
{
    printf("----------------------------------------"
           "----------------------------------------\n");
}

static void cmd_status(void)
{
    jbn_ipc_msg_t rsp;
    if (ipc_request("{\"cmd\":\"status\"}", &rsp) != 0) {
        printf("  [!] No response from daemon.\n");
        return;
    }
    /*
     * Response is JSON with fields like:
     *   dht_good_nodes, dht_total_nodes, nat_type, public_ip,
     *   uptime_s, peer_count, room_state
     * We print the raw JSON for now; a production build would parse it.
     */
    printf("  Network Status\n");
    print_divider();
    printf("  %s\n", rsp.json);
    jbn_ipc_msg_free(&rsp);
}

static void cmd_games(void)
{
    jbn_ipc_msg_t rsp;
    if (ipc_request("{\"cmd\":\"games\"}", &rsp) != 0) {
        printf("  [!] No response from daemon.\n");
        return;
    }
    printf("  Active Games\n");
    print_divider();
    printf("  %s\n", rsp.json);
    jbn_ipc_msg_free(&rsp);
}

static void cmd_rooms(const char *title_id)
{
    if (!title_id || !*title_id) {
        printf("  Usage: rooms <title_id>\n");
        return;
    }

    char json[256];
    snprintf(json, sizeof(json),
             "{\"cmd\":\"rooms\",\"title_id\":\"%s\"}", title_id);

    jbn_ipc_msg_t rsp;
    if (ipc_request(json, &rsp) != 0) {
        printf("  [!] No response from daemon.\n");
        return;
    }
    printf("  Rooms for %s\n", title_id);
    print_divider();
    printf("  %s\n", rsp.json);
    jbn_ipc_msg_free(&rsp);
}

static void cmd_diag(void)
{
    jbn_ipc_msg_t rsp;
    if (ipc_request("{\"cmd\":\"diag\"}", &rsp) != 0) {
        printf("  [!] No response from daemon.\n");
        return;
    }
    printf("  Diagnostics\n");
    print_divider();
    printf("  %s\n", rsp.json);
    jbn_ipc_msg_free(&rsp);
}

static void cmd_config(const char *args)
{
    char json[512];

    if (!args || !*args) {
        /* Show current config */
        snprintf(json, sizeof(json), "{\"cmd\":\"config\",\"action\":\"get\"}");
    } else {
        /*
         * Expect "key value" pairs, e.g.:
         *   config dht_port 6881
         *   config relay_enabled 1
         */
        char key[64] = {0};
        char val[128] = {0};
        if (sscanf(args, "%63s %127s", key, val) < 2) {
            printf("  Usage: config [<key> <value>]\n");
            printf("  Without arguments: show current configuration.\n");
            printf("  With key/value: update a setting.\n");
            return;
        }
        snprintf(json, sizeof(json),
                 "{\"cmd\":\"config\",\"action\":\"set\","
                 "\"key\":\"%s\",\"value\":\"%s\"}", key, val);
    }

    jbn_ipc_msg_t rsp;
    if (ipc_request(json, &rsp) != 0) {
        printf("  [!] No response from daemon.\n");
        return;
    }
    printf("  Configuration\n");
    print_divider();
    printf("  %s\n", rsp.json);
    jbn_ipc_msg_free(&rsp);
}

static void cmd_help(void)
{
    printf("  Commands\n");
    print_divider();
    printf("  status            Network status (DHT nodes, NAT type, peers)\n");
    printf("  games             List games with active player counts\n");
    printf("  rooms <title_id>  List rooms for a game\n");
    printf("  diag              Run diagnostics\n");
    printf("  config [key val]  Show or edit daemon configuration\n");
    printf("  help              Show this help\n");
    printf("  quit              Exit\n");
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

    if (strcmp(cmd, "status") == 0)      cmd_status();
    else if (strcmp(cmd, "games") == 0)  cmd_games();
    else if (strcmp(cmd, "rooms") == 0)  cmd_rooms(args);
    else if (strcmp(cmd, "diag") == 0)   cmd_diag();
    else if (strcmp(cmd, "config") == 0) cmd_config(*args ? args : NULL);
    else if (strcmp(cmd, "help") == 0)   cmd_help();
    else if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0)
        g_running = 0;
    else
        printf("  Unknown command: %s (type 'help' for commands)\n", cmd);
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
    jbn_ipc_msg_t rsp;
    if (ipc_request("{\"cmd\":\"status_brief\"}", &rsp) != 0)
        return;

    /*
     * Brief status is a single line, e.g.:
     *   "DHT:42 NAT:full-cone Peers:3 Room:hosting"
     * We print it as an overwritten status bar above the prompt.
     */
    printf("\r\033[K  [%s]\n", rsp.json);
    jbn_ipc_msg_free(&rsp);
}

/* -------------------------------------------------------------------------- */
/* Banner                                                                     */
/* -------------------------------------------------------------------------- */

static void print_banner(void)
{
    printf("\n");
    printf("  JBN PC Companion v%s\n", APP_VERSION);
    printf("  Decentralized multiplayer network -- crossplay bridge\n");
    print_divider();
    printf("  Type 'help' for commands, 'quit' to exit.\n\n");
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
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: jbn-pc [--daemon] [--sock <path>]\n");
            printf("  --daemon, -d   Start jbn-daemon in background\n");
            printf("  --sock, -s     IPC socket path override\n");
            printf("  --help, -h     Show this help\n");
            exit(0);
        } else if (strcmp(argv[i], "--version") == 0) {
            printf("jbn-pc %s\n", APP_VERSION);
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

    install_signals();

    if (jbn_net_init() != 0) {
        fprintf(stderr, "Failed to initialize network\n");
        return 1;
    }

    /* Ensure the data directory exists. */
    const char *data_dir = jbn_platform_data_dir();
    if (data_dir)
        jbn_platform_mkdir(data_dir);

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
        fprintf(stderr, "Could not connect to jbn-daemon. "
                "Is it running? Use --daemon to start it.\n");
        if (opts.start_daemon)
            stop_daemon();
        jbn_net_cleanup();
        return 1;
    }

    print_banner();

    /* Show initial status. */
    cmd_status();
    printf("\n");

    /* Main loop: poll stdin for commands, auto-refresh periodically. */
    uint64_t last_refresh = jbn_platform_time_ms();
    char line[MAX_CMD_LEN];

    while (g_running) {
        /* Print prompt */
        printf("jbn> ");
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
            } else {
                /* Check if it is time to refresh. */
                if (now - last_refresh >= REFRESH_INTERVAL_MS) {
                    auto_refresh();
                    last_refresh = now;
                    /* Reprint prompt since refresh may have printed a line */
                    printf("jbn> ");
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

    printf("\nShutting down...\n");

    ipc_disconnect();

    if (opts.start_daemon)
        stop_daemon();

    jbn_net_cleanup();
    return 0;
}
