/*
 * JBN Steam Proxy DLL -- entry point for steam_api64.dll replacement.
 *
 * This is the PC equivalent of hook/src/module_start.c.
 *
 * The game loads this DLL as "steam_api64.dll".  On startup we:
 * 1. Load the real steam_api64.dll (renamed to steam_api64_v.dll) so
 *    unhooked functions pass through transparently.
 * 2. Initialize the JBN Steam hook layer (IPC to daemon, vtables).
 * 3. Export every symbol the real DLL exports.  For the ~10 functions
 *    JBN needs to intercept, we return our custom implementations.
 *    Everything else forwards to the real DLL.
 *
 * Build target: steam_api64.dll (Windows x86_64).
 * Also builds as a .so on Linux/Proton with the same export surface.
 */

#include "steam_hook.h"
#include "jbn/platform.h"
#include "jbn/config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================================================================== */
/* Real DLL loading                                                   */
/* ================================================================== */

#ifdef JBN_PLATFORM_WINDOWS
    #include <windows.h>
    static HMODULE real_steam_dll;
#else
    #include <dlfcn.h>
    #include <dirent.h>
    static void *real_steam_dll;
#endif

/* Names we try when loading the original DLL.
 * The user (or installer) renames the real steam_api64.dll to one of these. */
static const char *real_dll_names[] = {
    "steam_api64_v.dll",
    "steam_api64_original.dll",
    "real_steam_api64.dll",
#ifndef JBN_PLATFORM_WINDOWS
    /* Linux / Proton */
    "steam_api64_v.so",
    "libsteam_api_v.so",
#endif
    NULL
};

static void *load_real_dll(void)
{
    for (int i = 0; real_dll_names[i]; i++) {
#ifdef JBN_PLATFORM_WINDOWS
        HMODULE h = LoadLibraryA(real_dll_names[i]);
        if (h) {
            JBN_LOG_INFO("steam proxy: loaded real DLL '%s'",
                         real_dll_names[i]);
            return h;
        }
#else
        void *h = dlopen(real_dll_names[i], RTLD_NOW);
        if (h) {
            JBN_LOG_INFO("steam proxy: loaded real .so '%s'",
                         real_dll_names[i]);
            return h;
        }
#endif
    }
    JBN_LOG_WARN("steam proxy: could not find real steam_api64 DLL -- "
                 "unhooked calls will fail");
    return NULL;
}

/* Resolve a function from the real DLL. */
static void *resolve_real(const char *name)
{
    if (!real_steam_dll)
        return NULL;
#ifdef JBN_PLATFORM_WINDOWS
    return (void *)GetProcAddress((HMODULE)real_steam_dll, name);
#else
    return dlsym(real_steam_dll, name);
#endif
}

/* ================================================================== */
/* Game module loading (DLL-based modules on PC)                      */
/* ================================================================== */

/*
 * On PS5 the hook loads game-specific SPRX modules.  On PC we load
 * a game-specific DLL from the modules/ directory.  The module exports
 * a jbn_module_register call, identical to the PS5 path.
 */

#ifdef JBN_PLATFORM_WINDOWS
static HMODULE game_module_dll;
#else
static void *game_module_dll;
#endif

static void load_game_module(void)
{
    /* Auto-detect title ID from executable name or config */
    /* For now, look for a module DLL next to the game exe */

    char path[512];
    jbn_config_path(path, sizeof(path), JBN_MODULES_NAME);

    char module_path[600];

#ifdef JBN_PLATFORM_WINDOWS
    /* Scan modules directory for any .dll file */
    WIN32_FIND_DATAA fd;
    char pattern[600];
    snprintf(pattern, sizeof(pattern), "%s%s*.dll", path, JBN_PATH_SEP);
    HANDLE hFind = FindFirstFileA(pattern, &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        snprintf(module_path, sizeof(module_path), "%s%s%s",
                 path, JBN_PATH_SEP, fd.cFileName);
        game_module_dll = LoadLibraryA(module_path);
        if (game_module_dll)
            JBN_LOG_INFO("steam proxy: loaded game module '%s'", module_path);
        FindClose(hFind);
    }
#else
    /* Scan modules directory for any .so file */
    DIR *dir = opendir(path);
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            size_t nlen = strlen(ent->d_name);
            if (nlen > 3 && strcmp(ent->d_name + nlen - 3, ".so") == 0) {
                snprintf(module_path, sizeof(module_path), "%s/%s",
                         path, ent->d_name);
                game_module_dll = dlopen(module_path, RTLD_NOW);
                if (game_module_dll)
                    JBN_LOG_INFO("steam proxy: loaded game module '%s'",
                                 module_path);
                break;
            }
        }
        closedir(dir);
    }
#endif
}

/* ================================================================== */
/* DLL entry point                                                    */
/* ================================================================== */

#ifdef JBN_PLATFORM_WINDOWS

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
    (void)hinstDLL;
    (void)lpvReserved;

    switch (fdwReason) {
    case DLL_PROCESS_ATTACH:
        jbn_net_init();
        real_steam_dll = load_real_dll();

        if (jbn_steam_hook_init() != 0) {
            /* Hook init failed but we still forward to the real DLL
             * so the game does not crash. */
            JBN_LOG_ERROR("steam proxy: hook init failed, running passthrough");
        }

        load_game_module();
        break;

    case DLL_PROCESS_DETACH:
        jbn_steam_hook_shutdown();

        if (game_module_dll) {
            FreeLibrary(game_module_dll);
            game_module_dll = NULL;
        }
        if (real_steam_dll) {
            FreeLibrary(real_steam_dll);
            real_steam_dll = NULL;
        }

        jbn_net_cleanup();
        break;
    }

    return TRUE;
}

#else /* Linux / macOS / Proton */

__attribute__((constructor))
static void proxy_init(void)
{
    jbn_net_init();
    real_steam_dll = load_real_dll();

    if (jbn_steam_hook_init() != 0) {
        JBN_LOG_ERROR("steam proxy: hook init failed, running passthrough");
    }

    load_game_module();
}

__attribute__((destructor))
static void proxy_fini(void)
{
    jbn_steam_hook_shutdown();

    if (game_module_dll) {
        dlclose(game_module_dll);
        game_module_dll = NULL;
    }
    if (real_steam_dll) {
        dlclose(real_steam_dll);
        real_steam_dll = NULL;
    }

    jbn_net_cleanup();
}

#endif

/* ================================================================== */
/* Exported Steam API functions                                       */
/*                                                                    */
/* JBN-intercepted functions return our custom vtable pointers.       */
/* Everything else forwards to the real DLL.                          */
/* ================================================================== */

/* Typedefs for forwarded function pointers */
typedef int  (*fn_SteamAPI_Init_t)(void);
typedef int  (*fn_SteamAPI_InitFlat_t)(void *err, int appid);
typedef void (*fn_SteamAPI_Shutdown_t)(void);
typedef void (*fn_SteamAPI_RunCallbacks_t)(void);
typedef void (*fn_SteamAPI_RegisterCallback_t)(void *cb, int id);
typedef void (*fn_SteamAPI_UnregisterCallback_t)(void *cb);
typedef void (*fn_SteamAPI_RegisterCallResult_t)(void *cb, uint64_t api_call);
typedef void (*fn_SteamAPI_UnregisterCallResult_t)(void *cb, uint64_t api_call);
typedef void *(*fn_accessor_t)(void);

/* --- SteamAPI_Init --- */
JBN_EXPORT int JBN_CALL SteamAPI_Init(void)
{
    fn_SteamAPI_Init_t real_fn =
        (fn_SteamAPI_Init_t)resolve_real("SteamAPI_Init");
    int result = real_fn ? real_fn() : 1; /* 1 = success if no real DLL */

    JBN_LOG_INFO("steam proxy: SteamAPI_Init -> %d", result);
    return result;
}

/* --- SteamAPI_InitFlat --- */
JBN_EXPORT int JBN_CALL SteamAPI_InitFlat(void *err_msg, int app_id)
{
    fn_SteamAPI_InitFlat_t real_fn =
        (fn_SteamAPI_InitFlat_t)resolve_real("SteamAPI_InitFlat");
    int result = real_fn ? real_fn(err_msg, app_id) : 0;

    JBN_LOG_INFO("steam proxy: SteamAPI_InitFlat(appid=%d) -> %d",
                 app_id, result);
    return result;
}

/* --- SteamAPI_Shutdown --- */
JBN_EXPORT void JBN_CALL SteamAPI_Shutdown(void)
{
    fn_SteamAPI_Shutdown_t real_fn =
        (fn_SteamAPI_Shutdown_t)resolve_real("SteamAPI_Shutdown");
    if (real_fn)
        real_fn();

    JBN_LOG_INFO("steam proxy: SteamAPI_Shutdown");
}

/* --- SteamAPI_RunCallbacks --- */
JBN_EXPORT void JBN_CALL SteamAPI_RunCallbacks(void)
{
    /* Pump real Steam callbacks first (if real DLL is loaded) */
    fn_SteamAPI_RunCallbacks_t real_fn =
        (fn_SteamAPI_RunCallbacks_t)resolve_real("SteamAPI_RunCallbacks");
    if (real_fn)
        real_fn();

    /* Then pump JBN synthetic callbacks */
    jbn_steam_hook_run_callbacks();
}

/* --- Callback registration --- */
JBN_EXPORT void JBN_CALL SteamAPI_RegisterCallback(void *cb, int id)
{
    /* Register with both real Steam (for non-intercepted callbacks)
     * and JBN (for synthetic callbacks) */
    fn_SteamAPI_RegisterCallback_t real_fn =
        (fn_SteamAPI_RegisterCallback_t)resolve_real("SteamAPI_RegisterCallback");
    if (real_fn)
        real_fn(cb, id);

    jbn_steam_register_callback((CCallbackBase *)cb, id);
}

JBN_EXPORT void JBN_CALL SteamAPI_UnregisterCallback(void *cb)
{
    fn_SteamAPI_UnregisterCallback_t real_fn =
        (fn_SteamAPI_UnregisterCallback_t)resolve_real(
            "SteamAPI_UnregisterCallback");
    if (real_fn)
        real_fn(cb);

    jbn_steam_unregister_callback((CCallbackBase *)cb);
}

JBN_EXPORT void JBN_CALL SteamAPI_RegisterCallResult(void *cb,
    uint64_t api_call)
{
    fn_SteamAPI_RegisterCallResult_t real_fn =
        (fn_SteamAPI_RegisterCallResult_t)resolve_real(
            "SteamAPI_RegisterCallResult");
    if (real_fn)
        real_fn(cb, api_call);

    jbn_steam_register_call_result((CCallbackBase *)cb, api_call);
}

JBN_EXPORT void JBN_CALL SteamAPI_UnregisterCallResult(void *cb,
    uint64_t api_call)
{
    fn_SteamAPI_UnregisterCallResult_t real_fn =
        (fn_SteamAPI_UnregisterCallResult_t)resolve_real(
            "SteamAPI_UnregisterCallResult");
    if (real_fn)
        real_fn(cb, api_call);

    jbn_steam_unregister_call_result((CCallbackBase *)cb, api_call);
}

/* --- Interface accessors --- */

/*
 * These are the key interception points.  The game calls e.g.
 * SteamMatchmaking() to get an ISteamMatchmaking*.  We return our
 * custom vtable instead of (or in addition to) the real one.
 */

JBN_EXPORT void * JBN_CALL SteamMatchmaking(void)
{
    return jbn_get_steam_matchmaking();
}

JBN_EXPORT void * JBN_CALL SteamNetworkingSockets(void)
{
    return jbn_get_steam_networking_sockets();
}

JBN_EXPORT void * JBN_CALL SteamUser(void)
{
    return jbn_get_steam_user();
}

/*
 * Flat (versioned) accessors used by newer SDK integrations.
 * Many games call these instead of the unversioned names above.
 */
JBN_EXPORT void * JBN_CALL SteamAPI_SteamMatchmaking_v009(void)
{
    return jbn_get_steam_matchmaking();
}

JBN_EXPORT void * JBN_CALL SteamAPI_SteamNetworkingSockets_SteamAPI_v012(void)
{
    return jbn_get_steam_networking_sockets();
}

JBN_EXPORT void * JBN_CALL SteamAPI_SteamUser_v023(void)
{
    return jbn_get_steam_user();
}

/* --- Passthrough for all other accessors --- */

/*
 * Macro to generate a forwarding stub for an exported accessor
 * function that JBN does not intercept.  The game gets the real
 * interface pointer from the real DLL.
 */
#define FORWARD_ACCESSOR(name)                              \
    JBN_EXPORT void * JBN_CALL name(void) {                 \
        fn_accessor_t fn = (fn_accessor_t)resolve_real(#name); \
        return fn ? fn() : NULL;                            \
    }

/* ISteamFriends -- not intercepted, forward to real DLL */
FORWARD_ACCESSOR(SteamFriends)
FORWARD_ACCESSOR(SteamAPI_SteamFriends_v017)

/* ISteamUtils -- not intercepted */
FORWARD_ACCESSOR(SteamUtils)
FORWARD_ACCESSOR(SteamAPI_SteamUtils_v010)

/* ISteamApps -- not intercepted */
FORWARD_ACCESSOR(SteamApps)
FORWARD_ACCESSOR(SteamAPI_SteamApps_v008)

/* ISteamRemoteStorage -- not intercepted */
FORWARD_ACCESSOR(SteamRemoteStorage)
FORWARD_ACCESSOR(SteamAPI_SteamRemoteStorage_v016)

/* ISteamUserStats -- not intercepted */
FORWARD_ACCESSOR(SteamUserStats)
FORWARD_ACCESSOR(SteamAPI_SteamUserStats_v012)

/* ISteamNetworking (legacy) -- not intercepted */
FORWARD_ACCESSOR(SteamNetworking)
FORWARD_ACCESSOR(SteamAPI_SteamNetworking_v006)

/* ISteamMatchmakingServers -- not used by FromSoft, forward */
FORWARD_ACCESSOR(SteamMatchmakingServers)
FORWARD_ACCESSOR(SteamAPI_SteamMatchmakingServers_v002)

/* ISteamInput / ISteamController -- not intercepted */
FORWARD_ACCESSOR(SteamInput)
FORWARD_ACCESSOR(SteamController)
FORWARD_ACCESSOR(SteamAPI_SteamInput_v006)

/* ISteamUGC -- not intercepted */
FORWARD_ACCESSOR(SteamUGC)
FORWARD_ACCESSOR(SteamAPI_SteamUGC_v018)

/* ISteamHTTP -- not intercepted */
FORWARD_ACCESSOR(SteamHTTP)
FORWARD_ACCESSOR(SteamAPI_SteamHTTP_v003)

/* ISteamInventory -- not intercepted */
FORWARD_ACCESSOR(SteamInventory)
FORWARD_ACCESSOR(SteamAPI_SteamInventory_v003)

/* ISteamNetworkingUtils -- not intercepted */
FORWARD_ACCESSOR(SteamNetworkingUtils)
FORWARD_ACCESSOR(SteamAPI_SteamNetworkingUtils_SteamAPI_v004)

/* ISteamNetworkingMessages -- not intercepted */
FORWARD_ACCESSOR(SteamNetworkingMessages)
FORWARD_ACCESSOR(SteamAPI_SteamNetworkingMessages_SteamAPI_v002)

/* ISteamParentalSettings -- not intercepted */
FORWARD_ACCESSOR(SteamParentalSettings)
FORWARD_ACCESSOR(SteamAPI_SteamParentalSettings_v001)

/* ISteamScreenshots -- not intercepted */
FORWARD_ACCESSOR(SteamScreenshots)
FORWARD_ACCESSOR(SteamAPI_SteamScreenshots_v003)

/* ISteamMusic / ISteamMusicRemote -- not intercepted */
FORWARD_ACCESSOR(SteamMusic)
FORWARD_ACCESSOR(SteamMusicRemote)

/* ISteamVideo -- not intercepted */
FORWARD_ACCESSOR(SteamVideo)

/* --- Additional commonly exported functions forwarded verbatim --- */

#define FORWARD_VOID(name)                                      \
    JBN_EXPORT void JBN_CALL name(void) {                       \
        typedef void (*fn_t)(void);                             \
        fn_t fn = (fn_t)resolve_real(#name);                    \
        if (fn) fn();                                           \
    }

#define FORWARD_INT(name)                                       \
    JBN_EXPORT int JBN_CALL name(void) {                        \
        typedef int (*fn_t)(void);                              \
        fn_t fn = (fn_t)resolve_real(#name);                    \
        return fn ? fn() : 0;                                   \
    }

FORWARD_INT(SteamAPI_RestartAppIfNecessary)
FORWARD_INT(SteamAPI_IsSteamRunning)

JBN_EXPORT HSteamPipe JBN_CALL SteamAPI_GetHSteamPipe(void)
{
    typedef HSteamPipe (*fn_t)(void);
    fn_t fn = (fn_t)resolve_real("SteamAPI_GetHSteamPipe");
    return fn ? fn() : 1;
}

JBN_EXPORT HSteamUser JBN_CALL SteamAPI_GetHSteamUser(void)
{
    typedef HSteamUser (*fn_t)(void);
    fn_t fn = (fn_t)resolve_real("SteamAPI_GetHSteamUser");
    return fn ? fn() : 1;
}

JBN_EXPORT void * JBN_CALL SteamInternal_FindOrCreateUserInterface(
    HSteamUser user, const char *version)
{
    /*
     * Some games use the versioned internal accessor.  Route the
     * interfaces JBN hooks through our vtables; forward the rest.
     */
    if (version) {
        if (strncmp(version, "SteamMatchMaking", 16) == 0)
            return jbn_get_steam_matchmaking();
        if (strncmp(version, "SteamNetworkingSockets", 22) == 0)
            return jbn_get_steam_networking_sockets();
        if (strncmp(version, "SteamUser", 9) == 0)
            return jbn_get_steam_user();
    }

    typedef void *(*fn_t)(HSteamUser, const char *);
    fn_t fn = (fn_t)resolve_real("SteamInternal_FindOrCreateUserInterface");
    return fn ? fn(user, version) : NULL;
}

JBN_EXPORT void * JBN_CALL SteamInternal_CreateInterface(const char *version)
{
    if (version) {
        if (strncmp(version, "SteamMatchMaking", 16) == 0)
            return jbn_get_steam_matchmaking();
        if (strncmp(version, "SteamNetworkingSockets", 22) == 0)
            return jbn_get_steam_networking_sockets();
        if (strncmp(version, "SteamUser", 9) == 0)
            return jbn_get_steam_user();
    }

    typedef void *(*fn_t)(const char *);
    fn_t fn = (fn_t)resolve_real("SteamInternal_CreateInterface");
    return fn ? fn(version) : NULL;
}

FORWARD_VOID(SteamAPI_ManualDispatch_Init)
FORWARD_VOID(SteamAPI_ManualDispatch_RunFrame)

JBN_EXPORT int JBN_CALL SteamAPI_ManualDispatch_GetNextCallback(
    HSteamPipe pipe, void *msg)
{
    typedef int (*fn_t)(HSteamPipe, void *);
    fn_t fn = (fn_t)resolve_real("SteamAPI_ManualDispatch_GetNextCallback");
    return fn ? fn(pipe, msg) : 0;
}

JBN_EXPORT void JBN_CALL SteamAPI_ManualDispatch_FreeLastCallback(
    HSteamPipe pipe)
{
    typedef void (*fn_t)(HSteamPipe);
    fn_t fn = (fn_t)resolve_real("SteamAPI_ManualDispatch_FreeLastCallback");
    if (fn) fn(pipe);
}

JBN_EXPORT int JBN_CALL SteamAPI_GetSteamInstallPath(void)
{
    typedef int (*fn_t)(void);
    fn_t fn = (fn_t)resolve_real("SteamAPI_GetSteamInstallPath");
    return fn ? fn() : 0;
}
