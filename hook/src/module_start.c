#include "np_matching2.h"
#include "np_cppwebapi.h"
#include "sfo_parser.h"

#include <stdio.h>
#include <string.h>

#include "../../core/include/jbn/platform.h"
#include "../../core/include/jbn/config.h"
#include "../../modules/common/module_api.h"

#ifdef JBN_PLATFORM_PS5
#include <kernel.h>  /* sceKernelLoadStartModule, sceKernelStopUnloadModule */
#endif

/*
 * SPRX entry point. Called when the module is loaded into a game process
 * via sceKernelLoadStartModule (triggered by ChronicInjector/ploader).
 */

/* Path to the game's metadata file inside the PS5 sandbox */
#define PARAM_SFO_PATH "/app0/sce_sys/param.sfo"

/* Maximum path length for module file paths */
#define MODULE_PATH_MAX 256

/* --- Module dispatch registry ---
 *
 * Game modules call jbn_module_register() from their module_start to hand
 * us their dispatch table. The hook code (np_matching2.c) calls
 * jbn_module_get_dispatch() to invoke game-specific overrides.
 */
static const jbn_module_dispatch_t *s_active_dispatch = NULL;

void jbn_module_register(const jbn_module_dispatch_t *dispatch)
{
    s_active_dispatch = dispatch;

    if (dispatch) {
        const jbn_module_info_t *info = NULL;
        if (dispatch->get_info)
            info = dispatch->get_info();
        if (info) {
            fprintf(stderr, "[jbn-hook] Module registered: %s (%s) v%s, max_players=%d\n",
                    info->title ? info->title : "?",
                    info->title_id ? info->title_id : "?",
                    info->version ? info->version : "?",
                    info->max_players);
        } else {
            fprintf(stderr, "[jbn-hook] Module registered (no info)\n");
        }
    } else {
        fprintf(stderr, "[jbn-hook] Module unregistered\n");
    }
}

const jbn_module_dispatch_t *jbn_module_get_dispatch(void)
{
    return s_active_dispatch;
}

/* --- Game module handle for unload on stop --- */
static int s_game_module_handle = -1;
static char s_loaded_title_id[SFO_TITLE_ID_MAX] = {0};

/*
 * Detect the running game's title ID by parsing /app0/sce_sys/param.sfo.
 * Returns 0 on success with title_id filled, -1 on failure.
 */
static int detect_title_id(char *title_id, size_t len)
{
    if (sfo_read_title_id(PARAM_SFO_PATH, title_id, len) != 0) {
        fprintf(stderr, "[jbn-hook] Failed to read TITLE_ID from %s\n",
                PARAM_SFO_PATH);
        return -1;
    }

    if (title_id[0] == '\0') {
        fprintf(stderr, "[jbn-hook] TITLE_ID is empty\n");
        return -1;
    }

    fprintf(stderr, "[jbn-hook] Detected game: %s\n", title_id);
    return 0;
}

/*
 * Build the module SPRX path for a given title ID.
 *
 * Modules are stored at: <data_dir>/modules/<TITLE_ID>.sprx
 * Example: /data/jbn/modules/CUSA03171.sprx
 */
static void build_module_path(char *out, size_t out_len, const char *title_id)
{
    char modules_dir[MODULE_PATH_MAX];
    jbn_config_path(modules_dir, sizeof(modules_dir), JBN_MODULES_NAME);
    snprintf(out, out_len, "%s/%s.sprx", modules_dir, title_id);
}

/*
 * Check if a file exists (simple fopen check).
 */
static int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    fclose(f);
    return 1;
}

/*
 * Load and start the game-specific module SPRX.
 *
 * On PS5, uses sceKernelLoadStartModule which:
 *   1. Loads the SPRX into the process address space
 *   2. Resolves imports against already-loaded modules (including us)
 *   3. Calls the module's module_start() entry point
 *
 * The game module's module_start() will call jbn_module_register() to
 * hand us its dispatch table, so after this call returns successfully,
 * jbn_module_get_dispatch() will return the game module's dispatch.
 */
static int load_game_module(const char *module_path)
{
#ifdef JBN_PLATFORM_PS5
    /*
     * sceKernelLoadStartModule(path, args_size, args, flags, option, result)
     * Returns a module handle (>= 0) on success, negative on error.
     */
    int handle = sceKernelLoadStartModule(module_path, 0, NULL, 0, NULL, NULL);
    if (handle < 0) {
        fprintf(stderr, "[jbn-hook] sceKernelLoadStartModule failed: 0x%08x\n",
                handle);
        return -1;
    }

    fprintf(stderr, "[jbn-hook] Loaded module: %s (handle=%d)\n",
            module_path, handle);
    return handle;
#else
    /*
     * Non-PS5 builds: for development/testing, the module loading is
     * a no-op. Game modules are linked statically in test builds.
     */
    fprintf(stderr, "[jbn-hook] Module loading not available on this platform: %s\n",
            module_path);
    (void)module_path;
    return -1;
#endif
}

/*
 * Stop and unload a previously loaded game module.
 */
static void unload_game_module(int handle)
{
    if (handle < 0)
        return;

#ifdef JBN_PLATFORM_PS5
    /*
     * sceKernelStopUnloadModule(handle, args_size, args, flags, option, result)
     * This calls the module's module_stop() first, then unloads it.
     */
    int ret = sceKernelStopUnloadModule(handle, 0, NULL, 0, NULL, NULL);
    if (ret < 0) {
        fprintf(stderr, "[jbn-hook] sceKernelStopUnloadModule failed: 0x%08x\n",
                ret);
    } else {
        fprintf(stderr, "[jbn-hook] Unloaded game module (handle=%d)\n", handle);
    }
#else
    (void)handle;
#endif
}

/* Track which hook sets were successfully installed */
static int s_np_matching2_active;
static int s_np_cppwebapi_active;

/* PS5 module entry points */
int module_start(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    fprintf(stderr, "[jbn-hook] module_start: initializing hooks\n");

    s_np_matching2_active = 0;
    s_np_cppwebapi_active = 0;

    /*
     * Detect which matchmaking API(s) the game uses and hook accordingly.
     *
     * Older games (pre-2023) use NpMatching2 exclusively.
     * Newer games (2023+, e.g. ASTRO BOT) use CppWebApi exclusively.
     * Some transitional games may link both libraries.
     *
     * We attempt to hook both; each init succeeds only if its library
     * is loaded in the process. At least one must succeed.
     */

    int nm2_rc = jbn_np_matching2_init();
    if (nm2_rc == 0) {
        s_np_matching2_active = 1;
        fprintf(stderr, "[jbn-hook] NpMatching2 hooks installed\n");
    } else {
        fprintf(stderr, "[jbn-hook] NpMatching2 not available "
                "(library not loaded)\n");
    }

    int cwa_rc = jbn_np_cppwebapi_init();
    if (cwa_rc == 0) {
        s_np_cppwebapi_active = 1;
        fprintf(stderr, "[jbn-hook] CppWebApi hooks installed\n");
    } else {
        fprintf(stderr, "[jbn-hook] CppWebApi not available "
                "(library not loaded)\n");
    }

    if (!s_np_matching2_active && !s_np_cppwebapi_active) {
        fprintf(stderr, "[jbn-hook] FATAL: Neither NpMatching2 nor CppWebApi "
                "hooks could be installed\n");
        return -1;
    }

    if (s_np_matching2_active && s_np_cppwebapi_active)
        fprintf(stderr, "[jbn-hook] Both hook sets active (transitional game)\n");
    else if (s_np_matching2_active)
        fprintf(stderr, "[jbn-hook] NpMatching2 mode (legacy game)\n");
    else
        fprintf(stderr, "[jbn-hook] CppWebApi mode (modern game)\n");

    /* --- Auto-detect game and load the matching module --- */

    char title_id[SFO_TITLE_ID_MAX];
    if (detect_title_id(title_id, sizeof(title_id)) != 0) {
        fprintf(stderr, "[jbn-hook] Could not detect title ID; "
                "proceeding without game module\n");
        return 0; /* Non-fatal: hook still works, just no game-specific logic */
    }

    /* Build path to the game module SPRX */
    char module_path[MODULE_PATH_MAX];
    build_module_path(module_path, sizeof(module_path), title_id);

    if (!file_exists(module_path)) {
        fprintf(stderr, "[jbn-hook] No module found for %s at %s\n",
                title_id, module_path);
        return 0; /* Non-fatal: unsupported game, hook still active */
    }

    /* Load the game module SPRX; its module_start will call
     * jbn_module_register() to give us the dispatch table. */
    int handle = load_game_module(module_path);
    if (handle < 0) {
        fprintf(stderr, "[jbn-hook] Failed to load module for %s\n", title_id);
        return 0; /* Non-fatal */
    }

    s_game_module_handle = handle;
    strncpy(s_loaded_title_id, title_id, sizeof(s_loaded_title_id) - 1);
    s_loaded_title_id[sizeof(s_loaded_title_id) - 1] = '\0';

    /* Verify the module registered itself */
    const jbn_module_dispatch_t *dispatch = jbn_module_get_dispatch();
    if (!dispatch) {
        fprintf(stderr, "[jbn-hook] WARNING: Module loaded but did not register "
                "a dispatch table\n");
    } else {
        /* Validate API version if get_info is available */
        if (dispatch->get_info) {
            const jbn_module_info_t *info = dispatch->get_info();
            if (info && info->api_version != JBN_MODULE_API_VERSION) {
                fprintf(stderr, "[jbn-hook] WARNING: Module API version mismatch "
                        "(module=%d, expected=%d)\n",
                        info->api_version, JBN_MODULE_API_VERSION);
            }
        }
    }

    return 0;
}

int module_stop(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    fprintf(stderr, "[jbn-hook] module_stop: cleaning up\n");

    /* Unload the game module first (its module_stop will call
     * jbn_module_register(NULL) to clear the dispatch table) */
    if (s_game_module_handle >= 0) {
        fprintf(stderr, "[jbn-hook] Unloading game module for %s\n",
                s_loaded_title_id);
        unload_game_module(s_game_module_handle);
        s_game_module_handle = -1;
        s_loaded_title_id[0] = '\0';
    }

    /* If the game module didn't clear its dispatch, do it now */
    if (s_active_dispatch) {
        fprintf(stderr, "[jbn-hook] Forcing dispatch table cleanup\n");
        s_active_dispatch = NULL;
    }

    if (s_np_matching2_active) {
        jbn_np_matching2_cleanup();
        s_np_matching2_active = 0;
        fprintf(stderr, "[jbn-hook] NpMatching2 hooks removed\n");
    }

    if (s_np_cppwebapi_active) {
        jbn_np_cppwebapi_cleanup();
        s_np_cppwebapi_active = 0;
        fprintf(stderr, "[jbn-hook] CppWebApi hooks removed\n");
    }

    return 0;
}
