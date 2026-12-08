// bobo-sifli M2 shell: owns the screen, runs the light-app launcher and the
// display bench on the main thread; console commands (src/shell_cmds.c) post
// requests to it.
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum bobo_cmd_op {
  BOBO_CMD_RUN = 1,     /* s = app id */
  BOBO_CMD_EXIT,        /* end the running app */
  BOBO_CMD_BENCH,       /* a = count, b = policy (0 dirty, 1 full, 2 legacy) */
  BOBO_CMD_INSTALL,     /* copy the test apps to the TF card test folder */
  BOBO_CMD_CLEANUP,     /* remove the TF card test folder */
  BOBO_CMD_LAUNCHER,    /* redraw the launcher */
  BOBO_CMD_STAT,
  BOBO_CMD_LS,          /* s = path */
  BOBO_CMD_POLICY,      /* a = policy */
  BOBO_CMD_UI,          /* SF-M4: the BoBo UI spike screen (A/B build) */
  BOBO_CMD_GFX,         /* SF-M5: GfxRenderer page, a = selection moves */
  BOBO_CMD_APP,         /* SF-M6: back to BoBo's own screens (activity framework, Home) */
};

/* Thread-safe: queues a request for the shell (main thread). */
int bobo_shell_post(int op, int a, int b, const char *s);
/* Debug input: synthetic events through bobo::input (same path as the drivers). */
int bobo_shell_inject_key(const char *name, int longPress);
int bobo_shell_inject_swipe(const char *dir, int x, int y);
int bobo_shell_inject_tap(int x, int y);

#ifdef __cplusplus
}

namespace bobo::shell {
void run();  // never returns
}
#endif
