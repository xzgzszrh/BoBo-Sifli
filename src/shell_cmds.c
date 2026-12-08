/* Console (MSH) commands of the bobo-sifli M2 shell. Each one queues a request
 * for the shell's thread or injects synthetic input; nothing here touches the
 * screen or the files directly. */
#include <rtthread.h>
#include <stdlib.h>
#include <string.h>

#ifdef RT_USING_FINSH
#include <finsh.h>

#include "shell.h"

static int policy_of(const char *s)
{
    if (!s || !strcmp(s, "dirty")) return 0;
    if (!strcmp(s, "full")) return 1;
    if (!strcmp(s, "legacy")) return 2;
    return -1;
}

static void bobo_run(int argc, char **argv)
{
    if (argc != 2) { rt_kprintf("usage: bobo_run <lua-2048|ink-lights|ink-dice>\n"); return; }
    bobo_shell_post(BOBO_CMD_RUN, 0, 0, argv[1]);
}
MSH_CMD_EXPORT(bobo_run, start a BoBo light app);

static void bobo_exit(int argc, char **argv)
{
    (void)argc; (void)argv;
    bobo_shell_post(BOBO_CMD_EXIT, 0, 0, RT_NULL);
}
MSH_CMD_EXPORT(bobo_exit, end the running light app);

static void bobo_bench(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 10;
    int p = policy_of(argc > 2 ? argv[2] : "dirty");
    /* SF-M5: waveform of the counter updates: partial = GL16_FAST (M2's), text = DU, mono = the
     * same box through the 1-bit frame with Fast (-> DU). */
    const char *w = argc > 3 ? argv[3] : "partial";
    int wave = !strcmp(w, "partial") ? 0 : !strcmp(w, "text") ? 1 : !strcmp(w, "mono") ? 2 : -1;
    if (n < 1 || p < 0 || wave < 0) { rt_kprintf("usage: bobo_bench [count] [dirty|full|legacy] [partial|text|mono]\n"); return; }
    bobo_shell_post(BOBO_CMD_BENCH, n, p | (wave << 4), RT_NULL);
}
MSH_CMD_EXPORT(bobo_bench, panel bench: test pattern then N counter updates);

static void bobo_policy(int argc, char **argv)
{
    int p = policy_of(argc > 1 ? argv[1] : RT_NULL);
    if (argc != 2 || p < 0) { rt_kprintf("usage: bobo_policy dirty|full|legacy\n"); return; }
    bobo_shell_post(BOBO_CMD_POLICY, p, 0, RT_NULL);
}
MSH_CMD_EXPORT(bobo_policy, panel submit policy for apps);

static void bobo_install(int argc, char **argv)
{
    (void)argc; (void)argv;
    bobo_shell_post(BOBO_CMD_INSTALL, 0, 0, RT_NULL);
}
MSH_CMD_EXPORT(bobo_install, copy the test light apps to /bobo-m2-test on the TF card);

static void bobo_cleanup(int argc, char **argv)
{
    (void)argc; (void)argv;
    bobo_shell_post(BOBO_CMD_CLEANUP, 0, 0, RT_NULL);
}
MSH_CMD_EXPORT(bobo_cleanup, remove /bobo-m2-test from the TF card);

static void bobo_home(int argc, char **argv)
{
    (void)argc; (void)argv;
    bobo_shell_post(BOBO_CMD_LAUNCHER, 0, 0, RT_NULL);
}
MSH_CMD_EXPORT(bobo_home, redraw the launcher);

static void bobo_ui(int argc, char **argv)
{
    (void)argc; (void)argv;
    bobo_shell_post(BOBO_CMD_UI, 0, 0, RT_NULL);
}
MSH_CMD_EXPORT(bobo_ui, open the BoBo language picker drawn by BoBo UI code (A/B build));

static void bobo_stat(int argc, char **argv)
{
    (void)argc; (void)argv;
    bobo_shell_post(BOBO_CMD_STAT, 0, 0, RT_NULL);
}
MSH_CMD_EXPORT(bobo_stat, panel stats memory and fonts);

static void bobo_ls(int argc, char **argv)
{
    bobo_shell_post(BOBO_CMD_LS, 0, 0, argc > 1 ? argv[1] : "/");
}
MSH_CMD_EXPORT(bobo_ls, list a TF card folder);

static void bobo_key(int argc, char **argv)
{
    if (argc < 2 || bobo_shell_inject_key(argv[1], argc > 2 && !strcmp(argv[2], "long")) != 0)
        rt_kprintf("usage: bobo_key up|down|power [long]\n");
}
MSH_CMD_EXPORT(bobo_key, inject a key press);

static void bobo_swipe(int argc, char **argv)
{
    int x = argc > 3 ? atoi(argv[2]) : 342, y = argc > 3 ? atoi(argv[3]) : 600;
    if (argc < 2 || bobo_shell_inject_swipe(argv[1], x, y) != 0)
        rt_kprintf("usage: bobo_swipe left|right|up|down [x y]\n");
}
MSH_CMD_EXPORT(bobo_swipe, inject a swipe);

static void bobo_tap(int argc, char **argv)
{
    if (argc != 3 || bobo_shell_inject_tap(atoi(argv[1]), atoi(argv[2])) != 0)
        rt_kprintf("usage: bobo_tap x y\n");
}
MSH_CMD_EXPORT(bobo_tap, inject a tap);

/* SF-M5: BoBo's GfxRenderer page (ui/gfx_screen.cpp): full refresh, then N selection moves (DU). */
static void bobo_gfx(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 6;
    bobo_shell_post(BOBO_CMD_GFX, n < 0 ? 0 : n, 0, RT_NULL);
}
MSH_CMD_EXPORT(bobo_gfx, GfxRenderer page then N selection moves);

/* SF-M6: back to BoBo's own screens (activity framework / Home) after bobo_ui, bobo_gfx or the launcher. */
static void bobo_app(int argc, char **argv)
{
    (void)argc; (void)argv;
    bobo_shell_post(BOBO_CMD_APP, 0, 0, RT_NULL);
}
MSH_CMD_EXPORT(bobo_app, back to BoBo Home (the activity framework));
#endif
