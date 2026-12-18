/*
 * Silent deaths on Switch: abort(), exit() and whatever goes to stderr.
 *
 * newlib's abort() returns to the HOME menu without a word (measured on the first
 * boot of the SDK, see switch_libc_supplement.c). rex::FatalError ends there, as do
 * std::terminate (an uncaught exception, a std::thread destroyed without join) and
 * Mesa's aborts. And they all warn on stderr first, which goes nowhere in an NRO.
 *
 * It has to be in the executable, in rexglue_switch_startup, and not in a library:
 * the definition of abort has to reach the link before the one in libc.a to
 * replace it.
 *
 *   stderr  -> <NRO folder>/logs/rex/rex_stderr.log, unbuffered, rewritten on every boot; only with the log on
 *              (sa2-nx 2026-10-08: RexSwitchRedirectStderr, called once the configuration is read, so a build with
 *              logging off writes no logs/ folder at all)
 *   abort() -> <NRO folder>/logs/rex/rex_crash.log with the stack, and error 2345-0101
 *   exit()  -> the same, error 2345-0103. The orderly shutdown does not go through exit()
 *              (see windowed_app_main_switch.cpp), so getting here means some library
 *              decided to end the process on its own.
 *
 * The rexglue logs go to <NRO folder>/logs/rex/ and not to sdmc:/switch/, so they do not mix with
 * those of other programs or with the game's, which go to <NRO folder>/logs/. The folder comes from
 * argv[0], which libnx fills in before the constructors. Without argv[0], sdmc:/switch/ is used.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <switch.h>

/* Filled in by libnx (argv.c), which does not declare them in its headers. */
extern int __system_argc;
extern char** __system_argv;

/* Ends in '/'. Computed once at startup and never changes: the fault handler reads it without allocating memory. */
static char g_rex_log_dir[FS_MAX_PATH] = "sdmc:/switch/";

const char* RexSwitchLogDir(void) {
    return g_rex_log_dir;
}

/* sa2-nx: the folders are created when something is written there (RexSwitchEnsureLogDir), not at startup. */
static void RexSwitchInitLogDir(void) {
    if (__system_argc < 1 || !__system_argv || !__system_argv[0]) {
        return;
    }
    const char* nro = __system_argv[0];
    const char* bar = strrchr(nro, '/');
    if (!bar) {
        return;
    }
    /* without a device ("/switch/..."), the SD one: the path must also work for fsdevTranslatePath */
    const char* vulkan_device = strchr(nro, ':') ? "" : "sdmc:";
    char dir[FS_MAX_PATH];
    int n = snprintf(dir, sizeof(dir), "%s%.*slogs", vulkan_device, (int)(bar - nro + 1), nro);
    if (n <= 0 || (size_t)n + sizeof("/rex/") > sizeof(dir)) {
        return;
    }
    strcat(dir, "/rex/");
    strcpy(g_rex_log_dir, dir);
}

/* Creates <NRO folder>/logs/rex/ (both levels) if missing. */
void RexSwitchEnsureLogDir(void) {
    char dir[FS_MAX_PATH];
    strcpy(dir, g_rex_log_dir);
    size_t n = strlen(dir);
    if (n && dir[n - 1] == '/') dir[--n] = '\0';
    char* rex = strrchr(dir, '/');
    if (rex) {
        *rex = '\0';
        mkdir(dir, 0777); /* logs */
        *rex = '/';
    }
    mkdir(dir, 0777); /* logs/rex */
}

/* stderr into <NRO folder>/logs/rex/rex_stderr.log (rewritten), unbuffered: called by the SDK once the configuration
   says the log goes to a file. */
void RexSwitchRedirectStderr(void) {
    RexSwitchEnsureLogDir();
    char path[FS_MAX_PATH];
    snprintf(path, sizeof(path), "%srex_stderr.log", g_rex_log_dir);
    if (freopen(path, "w", stderr)) {
        setvbuf(stderr, NULL, _IONBF, 0);
    }
}

void RexSwitchCrashLog(const char* reason, const ThreadExceptionDump* ctx, u64 stack, u64 pc);

void abort(void) {
    RexSwitchCrashLog("abort()", NULL, (u64)__builtin_frame_address(0),
                      (u64)__builtin_return_address(0));
    diagAbortWithResult(MAKERESULT(Module_Libnx, 101));
}

static void RexSwitchExitHook(void) {
    RexSwitchCrashLog("exit() outside an orderly shutdown", NULL, (u64)__builtin_frame_address(0),
                      (u64)__builtin_return_address(0));
    diagAbortWithResult(MAKERESULT(Module_Libnx, 103));
}

/*
 * Priority 101, the first one allowed: before any static constructor of the
 * SDK, which can also die. The SD is already mounted: __appInit runs before the
 * constructors.
 */
#if defined(__SWITCH2__)
/* Switch 2 port: see rex/ui/switch_boot_mark.h. <NRO folder>/boot.txt, rewritten at each launch. */
static char g_boot_path[FS_MAX_PATH] = "sdmc:/switch/mgr_boot.txt";
static u64 g_boot_start = 0;
static int g_boot_lines = 0;
/* Step mode: <NRO folder>/stop.txt holding a step number N makes the program leave by itself, back to the homebrew
   menu, right after writing step N, so the startup can be walked one step at a time without ever having to close
   a hung program from HOME. Only main-thread steps stop (the others are noted); 0 or no file: off. */
static int g_boot_stop_at = 0;

void RexBootMark(const char* step) {
    if (g_boot_lines > 400) return;
    const int number = ++g_boot_lines;
    FILE* f = fopen(g_boot_path, number > 1 ? "a" : "w");
    if (!f) return;
    const u64 ticks = armGetSystemTick() - g_boot_start;
    const bool main_thread = threadGetCurHandle() == envGetMainThreadHandle();
    fprintf(f, "%3d  %8.3f s  %s%s\n", number, (double)ticks / (double)armGetSystemTickFreq(), step,
            main_thread ? "" : "  (other thread)");
    const bool stop = g_boot_stop_at > 0 && number >= g_boot_stop_at && main_thread;
    if (stop) fprintf(f, "     stop.txt asked to stop at step %d: the application closes (HOME Menu)\n", g_boot_stop_at);
    fclose(f);
    if (stop) {
        /* The whole process ends (see ExitProcess in windowed_app_main_switch.cpp): returning to hbloader in the
           same process left the GPU session to the next launch, which then died starting the renderer. */
        extern u32 __nx_applet_exit_mode;
        extern void __libnx_exit(int rc) __attribute__((noreturn));
        __nx_applet_exit_mode = 1;
        __libnx_exit(0);
    }
}

static void RexBootMarkInit(void) {
    g_boot_start = armGetSystemTick();
    if (__system_argc >= 1 && __system_argv && __system_argv[0]) {
        const char* nro = __system_argv[0];
        const char* bar = strrchr(nro, '/');
        if (bar) {
            const char* device = strchr(nro, ':') ? "" : "sdmc:";
            snprintf(g_boot_path, sizeof(g_boot_path), "%s%.*sboot.txt", device, (int)(bar - nro + 1), nro);
        }
    }
    /* The launch before's file is kept (boot_precedent.txt): after a crash at the start, the next launch erased it. */
    {
        char previous[FS_MAX_PATH + 16];
        snprintf(previous, sizeof(previous), "%s", g_boot_path);
        char* base = strrchr(previous, '/');
        if (base) {
            strcpy(base + 1, "boot_precedent.txt");
            remove(previous);
            rename(g_boot_path, previous);
        }
    }
    char stop_path[FS_MAX_PATH];
    snprintf(stop_path, sizeof(stop_path), "%s", g_boot_path);
    char* name = strrchr(stop_path, '/');
    if (name) {
        strcpy(name + 1, "stop.txt");
        FILE* stop = fopen(stop_path, "r");
        if (stop) {
            if (fscanf(stop, "%d", &g_boot_stop_at) != 1) g_boot_stop_at = 0;
            fclose(stop);
        }
    }
    char line[FS_MAX_PATH + 64];
    snprintf(line, sizeof(line), "start (constructor 101), argc %d, argv[0] %s", __system_argc,
             (__system_argc >= 1 && __system_argv && __system_argv[0]) ? __system_argv[0] : "(none)");
    RexBootMark(line);
}
#endif

__attribute__((constructor(101)))
static void RexSwitchCrashHooksInit(void) {
#if defined(__SWITCH2__)
    RexBootMarkInit();
#endif
    RexSwitchInitLogDir();
    atexit(RexSwitchExitHook);
#if defined(__SWITCH2__)
    char line[FS_MAX_PATH + 32];
    snprintf(line, sizeof(line), "log folder %s", g_rex_log_dir);
    RexBootMark(line);
#endif
}
