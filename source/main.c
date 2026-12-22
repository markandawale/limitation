// Playtime countdown plugin for GoldHEN (PS4).
// Config: /data/GoldHEN/playtime.ini
//   line 1: play time in minutes (default 60)
//   line 2: grace seconds after time is up (default 30)
//   line 3: time zone offset in minutes from UTC, for the daily reset (default 0)
//           e.g. India = 330, UK = 0, US Eastern = -300
// The limit is a DAILY total shared by all games. Used time is saved in
//   /data/GoldHEN/playtime_state.txt and resets at local midnight.
// Example:
//   120
//   30
//   330

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <orbis/libkernel.h>
#include <orbis/CommonDialog.h>   // types only
#include <orbis/MsgDialog.h>      // types only

#ifndef attr_public
#define attr_public __attribute__((visibility("default")))
#endif
#ifndef attr_module_hidden
#define attr_module_hidden __attribute__((weak)) __attribute__((visibility("hidden")))
#endif

attr_public const char *g_pluginName = "playtime_timer";
attr_public const char *g_pluginDesc = "Countdown timer with dialog and game close";
attr_public const char *g_pluginAuth = "you";
attr_public uint32_t g_pluginVersion = 0x00000200;

// Private names so they can't clash with toolchain headers.
extern int k_get_app_info(int pid, void *info) __asm__("sceKernelGetAppInfo") __attribute__((weak));
extern int ss_kill_app(int appId, int a, int b, int c) __asm__("sceSystemServiceKillApp") __attribute__((weak));
extern int k_load_module(const char *path, size_t args, const void *argp,
                         unsigned flags, void *opt, int *res) __asm__("sceKernelLoadStartModule");
extern int k_dlsym(int handle, const char *name, void **addr) __asm__("sceKernelDlsym");
extern int getpid(void);

#define CONFIG_PATH "/data/GoldHEN/playtime.ini"
#define DEFAULT_MINUTES 60
#define DEFAULT_GRACE   30
#define NAG_INTERVAL_SEC 30

// ---------- helpers ----------

static void notify(const char *msg) {
    OrbisNotificationRequest req;
    memset(&req, 0, sizeof(req));
    req.type = 0;
    req.useIconImageUri = 0;
    strncpy(req.message, msg, sizeof(req.message) - 1);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

#define STATE_PATH "/data/GoldHEN/playtime_state.txt"

static void read_config(int *minutes, int *grace, int *tz) {
    *minutes = DEFAULT_MINUTES;
    *grace = DEFAULT_GRACE;
    *tz = 0;
    FILE *f = fopen(CONFIG_PATH, "r");
    if (!f) return;
    int m = 0, g = 0, z = 0;
    int n = fscanf(f, "%d %d %d", &m, &g, &z);
    if (n >= 1 && m > 0) *minutes = m;
    if (n >= 2 && g > 0) *grace = g;
    if (n >= 3) *tz = z;
    fclose(f);
}

static long today_number(int tz_minutes) {
    return (long)(time(NULL) + (long)tz_minutes * 60) / 86400;
}

// State file: "<day number> <seconds used today>"
static long load_used(long today) {
    FILE *f = fopen(STATE_PATH, "r");
    if (!f) return 0;
    long day = -1, used = 0;
    if (fscanf(f, "%ld %ld", &day, &used) != 2) { day = -1; used = 0; }
    fclose(f);
    if (day != today || used < 0) return 0;
    return used;
}

static void save_used(long today, long used) {
    FILE *f = fopen(STATE_PATH, "w");
    if (!f) return;
    fprintf(f, "%ld %ld\n", today, used);
    fclose(f);
}

static int get_app_id(void) {
    if (k_get_app_info) {
        char buf[512];
        memset(buf, 0, sizeof(buf));
        if (k_get_app_info(getpid(), buf) == 0) {
            int id = *(int *)buf;   // app_id is the first field
            if (id > 0) return id;
        }
    }
    return -1;
}

static void close_game(void) {
    int appId = get_app_id();
    if (appId > 0 && ss_kill_app) {
        ss_kill_app(appId, -1, 0, 0);
    } else {
        notify("Could not find app id to close");
    }
}

// ---------- system dialog (functions resolved at runtime) ----------

typedef int (*fn_void)(void);
typedef int (*fn_open)(const OrbisMsgDialogParam *);
typedef int (*fn_setmsg)(int target, const char *msg);
typedef int (*fn_setval)(int target, uint32_t value);

static fn_void   d_common_init, d_msg_init, d_status, d_close, d_term;
static fn_open   d_open;
static fn_setmsg d_setmsg;
static fn_setval d_setval;

// Search every loaded module for an exported symbol.
// (Module handles are small integers, so we just try them all.)
static void *find_sym(const char *name) {
    for (int h = 0; h < 1024; h++) {
        void *p = NULL;
        if (k_dlsym(h, name, &p) == 0 && p) return p;
    }
    return NULL;
}

static void try_load_modules(void) {
    static const char *paths[] = {
        "/system/common/lib/libSceCommonDialog.sprx",
        "/system/common/lib/libSceMsgDialog.sprx",
        "libSceCommonDialog.sprx",
        "libSceMsgDialog.sprx",
    };
    for (int i = 0; i < 4; i++) {
        k_load_module(paths[i], 0, NULL, 0, NULL, NULL);
    }
}

static int dialog_load(void) {
    d_msg_init = (fn_void)find_sym("sceMsgDialogInitialize");
    if (!d_msg_init) {
        // Not loaded by the game: try to load the system modules ourselves.
        try_load_modules();
        d_msg_init = (fn_void)find_sym("sceMsgDialogInitialize");
    }
    if (!d_msg_init) return -101;   // module not found anywhere

    d_common_init = (fn_void)find_sym("sceCommonDialogInitialize");
    d_open   = (fn_open)find_sym("sceMsgDialogOpen");
    d_status = (fn_void)find_sym("sceMsgDialogUpdateStatus");
    d_close  = (fn_void)find_sym("sceMsgDialogClose");
    d_term   = (fn_void)find_sym("sceMsgDialogTerminate");
    d_setmsg = (fn_setmsg)find_sym("sceMsgDialogProgressBarSetMsg");
    d_setval = (fn_setval)find_sym("sceMsgDialogProgressBarSetValue");

    if (!d_open) return -3;
    if (!d_status) return -4;
    if (!d_close) return -5;
    if (!d_term) return -6;
    if (!d_setmsg) return -7;
    if (!d_setval) return -8;

    if (d_common_init) d_common_init();
    d_msg_init();
    return 0;
}

static int get_user_id(void) {
    int (*get_initial)(int *) = (int (*)(int *))find_sym("sceUserServiceGetInitialUser");
    if (!get_initial) return 0;
    int uid = 0;
    if (get_initial(&uid) != 0) return 0;
    return uid;
}

static int g_last_status = 0;
static char g_dialog_text[128];
static OrbisMsgDialogParam g_param;
static OrbisMsgDialogProgressBarParam g_bar;

static int dialog_open(const char *first_msg) {
    memset(&g_param, 0, sizeof(g_param));
    memset(&g_bar, 0, sizeof(g_bar));

    // Same as Sony's _sceCommonDialogBaseParamInit()
    g_param.baseParam.size = sizeof(g_param.baseParam);
    g_param.baseParam.magic = (uint32_t)(0xC0D1A109ULL + (uint64_t)&g_param.baseParam);
    g_param.size = sizeof(g_param);
    g_param.mode = ORBIS_MSG_DIALOG_MODE_PROGRESS_BAR;
    g_param.userId = get_user_id();

    strncpy(g_dialog_text, first_msg, sizeof(g_dialog_text) - 1);
    g_bar.barType = ORBIS_MSG_DIALOG_PROGRESSBAR_TYPE_PERCENTAGE;
    g_bar.msg = g_dialog_text;
    g_param.progBarParam = &g_bar;

    int r = d_open(&g_param);
    if (r != 0) {
        char m[64];
        snprintf(m, sizeof(m), "Dialog open failed: 0x%08X", (unsigned)r);
        notify(m);
        return -1;
    }

    // wait until the dialog is actually running (status 2)
    for (int i = 0; i < 30; i++) {
        g_last_status = d_status();
        if (g_last_status == 2) return 0;
        sceKernelUsleep(100000);
    }
    {
        char m[64];
        snprintf(m, sizeof(m), "Dialog not running, status %d", g_last_status);
        notify(m);
    }
    return -2;
}

// ---------- time up sequence ----------

static void time_up_action(int grace) {
    int lr = dialog_load();
    int dialog_ok = (lr == 0);
    if (!dialog_ok) {
        char m[64];
        snprintf(m, sizeof(m), "Dialog load failed: code %d", lr);
        notify(m);
    }
    if (dialog_ok) {
        char msg[128];
        snprintf(msg, sizeof(msg), "PLAY TIME IS OVER!\nThe game will close in %d seconds.", grace);
        dialog_ok = (dialog_open(msg) == 0);
    }

    if (!dialog_ok) {
        // Fallback: notifications only
        notify("Play time is over!");
    }

    for (int left = grace; left > 0; left--) {
        if (dialog_ok) {
            char msg[128];
            snprintf(msg, sizeof(msg), "PLAY TIME IS OVER!\nThe game will close in %d seconds.", left);
            d_setmsg(0, msg);
            d_setval(0, (uint32_t)((left * 100) / grace));
        } else if (left == grace / 2 || left == 10 || left == 5) {
            char msg[64];
            snprintf(msg, sizeof(msg), "Game closes in %d s", left);
            notify(msg);
        }
        sceKernelSleep(1);
    }

    if (dialog_ok) {
        d_close();
        d_term();
    }

    // Close the game; if it is still alive, nag and retry.
    for (int tries = 0; tries < 1000; tries++) {
        notify("Play time is over! Closing the game...");
        close_game();
        sceKernelSleep(NAG_INTERVAL_SEC);
    }
}

static void *timer_thread(void *arg) {
    (void)arg;
    int minutes, grace, tz;
    read_config(&minutes, &grace, &tz);
    long limit = (long)minutes * 60;
    char buf[64];

    sceKernelSleep(20);  // let the game finish starting

    long today = today_number(tz);
    long used = load_used(today);
    long left = limit - used;

    if (left > 0) {
        long h = left / 3600, m = (left % 3600) / 60;
        if (h > 0)
            snprintf(buf, sizeof(buf), "Time left today: %ldh %ldm", h, m);
        else
            snprintf(buf, sizeof(buf), "Time left today: %ld min", m > 0 ? m : 1);
        notify(buf);
    }

    int since_save = 0;
    while (left > 0) {
        // Warnings count down from the END of the daily limit.
        if (left == 30 * 60 || left == 15 * 60 || left == 10 * 60 ||
            left == 5 * 60 || left == 60) {
            snprintf(buf, sizeof(buf), "%ld min left", left / 60);
            notify(buf);
        }
        sceKernelSleep(1);
        used++;
        since_save++;

        // New day started while playing: reset the counter.
        if ((used % 60) == 0) {
            long now_day = today_number(tz);
            if (now_day != today) {
                today = now_day;
                used = 0;
                since_save = 10;
            }
        }
        left = limit - used;

        if (since_save >= 10) {   // save progress every 10 seconds
            save_used(today, used);
            since_save = 0;
        }
    }
    save_used(today, limit);
    time_up_action(grace);
    return NULL;
}

int32_t attr_module_hidden module_start(size_t argc, const void *args) {
    (void)argc; (void)args;
    OrbisPthread thread;
    scePthreadCreate(&thread, NULL, timer_thread, NULL, "playtime_timer");
    return 0;
}

int32_t attr_module_hidden module_stop(size_t argc, const void *args) {
    (void)argc; (void)args;
    return 0;
}
