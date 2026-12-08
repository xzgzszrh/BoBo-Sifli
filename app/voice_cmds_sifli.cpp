// bobo-sifli SF-INT: console for BoBo's AI assistant on SiFli - the ESP32 serial "CMD:VOICE:<arg>" (src/ai/VoiceDebug.cpp
// voice::debugCommand, unchanged) from the RT-Thread shell, run on the UI loop as main.cpp runs it.
//   bobo_voice START | SAY:<text> | STATUS | STOP | INTERRUPT | ROUTE:<provider> | VOL:<0-100> | END ...
//   bobo_voice reply      the assistant's current snapshot (phase, the user line, the reply text, error, timings)
// Measurements (SF-INT): BOBO_VOICE lines with the phase changes and their times since the last START/SAY.
#include <finsh.h>
#include <rtthread.h>

#include <cstdio>
#include <cstring>

#include "ai/VoiceAssistant.h"
#include "ai/VoiceDebug.h"

namespace {
char g_cmd[300];
volatile bool g_pending = false;
uint32_t g_markMs = 0;
voice::Phase g_lastPhase = voice::Phase::Idle;
uint32_t g_lastRev = 0;
bool g_watch = false;

uint32_t nowMs() { return static_cast<uint32_t>(rt_tick_get_millisecond()); }

void printSnapshot(const char* why) {
  voice::Snapshot s;
  voice::assistant().snapshot(s);
  rt_kprintf("BOBO_VOICE %s t=%lu ms phase=%s rev=%lu route=%u mic=%u offline=%d err=\"%s\"\n", why,
             static_cast<unsigned long>(nowMs() - g_markMs), voice::phaseLabel(s.phase),
             static_cast<unsigned long>(s.revision), static_cast<unsigned>(s.route), static_cast<unsigned>(s.micPeak),
             s.offline ? 1 : 0, s.error);
  if (s.user[0]) rt_kprintf("BOBO_VOICE user: %s\n", s.user);
  if (s.reply[0]) rt_kprintf("BOBO_VOICE reply: %s\n", s.reply);
  if (s.tool[0]) rt_kprintf("BOBO_VOICE tool: %s\n", s.tool);
}
}  // namespace

// From the UI loop (app/bobo_app_sifli.cpp bobo_app_sifli_poll_console).
void bobo_voice_poll_ui() {
  if (g_pending) {
    g_pending = false;
    if (!strcmp(g_cmd, "reply")) {
      printSnapshot("snapshot");
    } else {
      if (!strcmp(g_cmd, "START") || !strncmp(g_cmd, "SAY:", 4)) {
        g_markMs = nowMs();
        g_watch = true;
      }
      voice::debugCommand(g_cmd);
    }
  }
  if (!g_watch) return;
  voice::Snapshot s;
  voice::assistant().snapshot(s);
  if (s.phase != g_lastPhase || s.revision != g_lastRev) {
    if (s.phase != g_lastPhase)
      rt_kprintf("BOBO_VOICE phase %s -> %s at %lu ms\n", voice::phaseLabel(g_lastPhase), voice::phaseLabel(s.phase),
                 static_cast<unsigned long>(nowMs() - g_markMs));
    g_lastPhase = s.phase;
    g_lastRev = s.revision;
  }
  if (s.phase == voice::Phase::Idle && !voice::assistant().running()) g_watch = false;
}

static void bobo_voice(int argc, char** argv) {
  if (argc < 2) {
    rt_kprintf("usage: bobo_voice START|SAY:<text>|STATUS|STOP|INTERRUPT|ROUTE:<p>|VOL:<n>|END|reply\n");
    return;
  }
  // msh splits on spaces: put the words back together (SAY:<a sentence>).
  size_t at = 0;
  for (int i = 1; i < argc && at < sizeof(g_cmd) - 1; ++i) {
    const int n = snprintf(g_cmd + at, sizeof(g_cmd) - at, "%s%s", i > 1 ? " " : "", argv[i]);
    if (n < 0) break;
    at += static_cast<size_t>(n);
  }
  g_pending = true;
}
MSH_CMD_EXPORT(bobo_voice, BoBo AI assistant (CMD:VOICE): START / SAY:<text> / STATUS / STOP / reply);
