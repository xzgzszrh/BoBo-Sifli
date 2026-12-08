#include "wlan_log.h"
#include "aic_log.h"

#include <rtthread.h>
#include <stdarg.h>
#include <string.h>

/* A single aligned word is read/written atomically on the Cortex-M target. */
static volatile unsigned int severity_limit = DBG_SEV_IDX_WRN;

/* bobo-sifli SF-WIFI (join instrumentation). While a join runs (wlan_log_join_window), INFO of the modules that
 * carry the association / 4-way-handshake story is let through the gate (level 2: VERBOSE too). Every line the AIC
 * host library prints passes __wrap_aicwf_log_printf below, which decides on the FORMAT string before anything is
 * formatted: formats that can carry an SSID, a passphrase or key material are dropped (the library has e.g.
 * "ssid:%s pw:%s", "psk \"%s\"" and hexdumps), at level 1 only formats with a join-relevant keyword pass. What is
 * printed then has every MAC address replaced by a 16-bit hash ("<bss:xxxx>") and the current SSID / passphrase
 * (wlan_log_set_redact) overwritten with '*' as a second line of defence. Nothing secret reaches the console. */
static volatile unsigned int trace_level = 1; /* 0: gate as before, no join window; 1: allowlist; 2: all not denied */
static volatile unsigned int join_window;
static const char *volatile redact_a;
static const char *volatile redact_b;
static volatile unsigned int lines_passed, lines_denied, eapol_rx;
unsigned int wlan_log_eapol_rx(void) { return eapol_rx; }

/* v1713: the 4-way handshake as the AIC library's wpa_supplicant sees it - not from its log (the log depends on the
 * trace level and on the library's format strings). D40-N libaic8800_driver.a, disassembly 11-23:
 * - wpa_supplicant_rx_eapol (wpa_supplicant.c.o) tail-calls wpa_sm_rx_eapol(sm, src, buf, len) (wpa.c.o, four
 *   register arguments) for each EAPOL-Key frame of a WPA/WPA2-PSK network;
 * - wpas_event_disconnect (events.c.o) calls wpas_auth_failed(wpa_s, "WRONG_KEY") (two arguments) when the link
 *   drops while wpa_state == 7 (WPA_4WAY_HANDSHAKE) on a PSK key management (mask 0xd42) - hostap's
 *   could_be_psk_mismatch(), "4-Way Handshake failed - pre-shared key may be incorrect"; and with "AUTH_FAILED" for
 *   802.1X (reason 23), counted apart.
 * Both calls cross object files, so -Wl,--wrap reaches them. If a library update renames either function, the link
 * fails (__real_ undefined) instead of the count silently staying 0. */
extern int __real_wpa_sm_rx_eapol(void *sm, const unsigned char *src, const unsigned char *buf, unsigned int len);
extern void __real_wpas_auth_failed(void *wpa_s, char *reason);
/* v1716: wpas_glue.c.o's _wpa_supplicant_set_state (the wpa_sm's state changes, e.g. to WPA_4WAY_HANDSHAKE = 7 while
 * it answers message 1) and events.c.o call wpa_supplicant_set_state(wpa_s, state) in wpa_supplicant.c.o: wrapped to
 * know the supplicant and its state. wpa_supplicant_deauthenticate(wpa_s, reason) (wpa_supplicant.c.o, exported)
 * sends the deauthentication and feeds the supplicant its own EVENT_DEAUTH (locally generated), as hostap does. */
extern void __real_wpa_supplicant_set_state(void *wpa_s, int state);
extern void wpa_supplicant_deauthenticate(void *wpa_s, unsigned short reason_code);
static volatile unsigned int wpa_eapol_key_rx, wpa_wrong_key, wpa_auth_failed_other;
static void *volatile wpa_s_seen;
static volatile int wpa_state_seen = -1;
static volatile int join_guard, join_m1_abort;
static volatile unsigned int join_m1, join_m3, join_cuts;
void __wrap_wpa_supplicant_set_state(void *wpa_s, int state)
{
    wpa_s_seen = wpa_s;
    wpa_state_seen = state;
    __real_wpa_supplicant_set_state(wpa_s, state);
}
int __wrap_wpa_sm_rx_eapol(void *sm, const unsigned char *src, const unsigned char *buf, unsigned int len)
{
    /* EAPOL header (version, type 3 = Key, length 2) + descriptor type + Key Information (big endian): pairwise
     * 0x0008, ack 0x0080, mic 0x0100. Message 1 = pairwise + ack without mic; message 3 = pairwise + ack + mic. */
    const unsigned int key_info = (buf && len >= 7 && buf[1] == 3) ? ((unsigned int)buf[5] << 8 | buf[6]) : 0;
    const int m1 = (key_info & 0x0188) == 0x0088, m3 = (key_info & 0x0188) == 0x0188;
    int r;
    ++wpa_eapol_key_rx;
    r = __real_wpa_sm_rx_eapol(sm, src, buf, len);
    if (join_guard)
    {
        if (m3)
            ++join_m3;
        if (m1)
            ++join_m1;
        /* v1716: with the right passphrase message 3 follows our message 2 within ~20 ms (board 11-23, 10 of 10) and
         * message 1 is not sent again. Message 1 again and again = our message 2 failed its MIC check: the handshake
         * ends here (reason 15, 4-way handshake timeout) instead of waiting for the AP (network B gives up after
         * 11.9 s). Never after a message 3, never outside a join attempt (wlan_wpa_join_begin/end), only in
         * WPA_4WAY_HANDSHAKE. The supplicant's own disconnect path then gives its WRONG_KEY verdict. */
        if (m1 && join_m1_abort > 0 && join_m1 >= (unsigned int)join_m1_abort && !join_m3 &&
            wpa_state_seen == 7 && wpa_s_seen)
        {
            join_guard = 0;
            ++join_cuts;
            wpa_supplicant_deauthenticate(wpa_s_seen, 15);
        }
    }
    return r;
}
void wlan_wpa_join_begin(int m1_abort)
{
    join_m1 = join_m3 = 0;
    join_m1_abort = m1_abort;
    join_guard = 1;
}
void wlan_wpa_join_end(void) { join_guard = 0; }
unsigned int wlan_wpa_join_m1(void) { return join_m1; }
unsigned int wlan_wpa_join_cuts(void) { return join_cuts; }
void __wrap_wpas_auth_failed(void *wpa_s, char *reason)
{
    if (reason && !strcmp(reason, "WRONG_KEY"))
        ++wpa_wrong_key;
    else
        ++wpa_auth_failed_other;
    __real_wpas_auth_failed(wpa_s, reason);
}
unsigned int wlan_wpa_eapol_key_rx(void) { return wpa_eapol_key_rx; }
unsigned int wlan_wpa_wrong_key(void) { return wpa_wrong_key; }

#define JOIN_MODULES ((1u << DBG_MOD_IDX_MACIF) | (1u << DBG_MOD_IDX_FHOST) | (1u << DBG_MOD_IDX_WPA) | \
                      (1u << DBG_MOD_IDX_APP))

void wlan_log_set_verbose(bool verbose)
{
    severity_limit = verbose ? DBG_SEV_IDX_VRB : DBG_SEV_IDX_WRN;
}

void wlan_log_set_trace(unsigned int level) { trace_level = level > 2 ? 2 : level; }
unsigned int wlan_log_trace(void) { return trace_level; }
void wlan_log_join_window(bool open) { join_window = open ? 1u : 0u; }
void wlan_log_set_redact(const char *ssid, const char *passphrase)
{
    redact_a = ssid;
    redact_b = passphrase;
}
void wlan_log_counters(unsigned int *passed, unsigned int *denied)
{
    if (passed) *passed = lines_passed;
    if (denied) *denied = lines_denied;
}

/* The thread whose last gate answer was "yes, but only because of the join window" (its next line is then held
 * to the allowlist at level 1). Racy across threads by design: a misclassified line is at worst dropped or printed
 * as before; the deny list applies to every line regardless. */
static rt_thread_t volatile window_thread;

int __wrap_platform_test_module_severity(unsigned int module, unsigned int severity)
{
    unsigned int limit = severity_limit;
    if (join_window && trace_level && module < DBG_MOD_IDX_MAX && (JOIN_MODULES & (1u << module)) &&
        limit < DBG_SEV_IDX_INF)
        limit = trace_level >= 2 ? DBG_SEV_IDX_VRB : DBG_SEV_IDX_INF;
    int pass = module < DBG_MOD_IDX_MAX &&
        (CONFIG_LOG_MODULES & (1u << module)) &&
        severity >= DBG_SEV_IDX_CRT && severity <= CONFIG_LOG_LEVEL &&
        severity <= limit;
    if (pass)
        window_thread = severity > severity_limit ? rt_thread_self() : RT_NULL;
    return pass;
}

/* Formats that may carry a name, a passphrase or key material: never printed (case variants listed). */
static const char *const deny_tokens[] = {
    "ssid", "SSID", "Ssid", "psk", "PSK", "Psk", "pw:", "pw=", "passw", "Passw", "PASSW", "passphrase",
    "hexdump", "PMK", "pmk", "PTK", "ptk", "GTK", "gtk", "KCK", "KEK", "once", "ONCE", "%016ll", "dentity",
    "secret", "new_key", "key=", "Key=", "KEY=", "wep_key", "sae_password", "Password", RT_NULL};
/* Level 1: a format must name one of these to be printed. */
static const char *const allow_tokens[] = {
    "reason", "status", "timeout", "Timeout", "entering state", "EAPOL", "auth", "Auth", "assoc", "Assoc",
    "disconnect", "Disconnect", "Disassoc", "disassoc", "deauth", "Deauth", "fail", "Fail", "FAIL", "err", "Err",
    "ERR", "blacklist", "SAE", "PMF", "MFP", "mfp", "pmf", "CTRL-EVENT", "connect", "Connect", "retry", "Retry",
    "chcnt", "scan", "Scan", "CINIT", "temp_comp", "intstatus", "WPA:", "RSN", "State", "state", "beacon",
    "Beacon", "rssi", "RSSI", "dBm", RT_NULL};

static bool has_any(const char *fmt, const char *const *tokens)
{
    for (; *tokens; ++tokens)
        if (strstr(fmt, *tokens)) return true;
    return false;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* MAC addresses ("a:b:c:d:e:f", 1-2 hex digits a group) -> "<bss:xxxx>" (FNV-1a of the 6 bytes, low 16 bits). */
static void redact_macs(char *s)
{
    static const char hex[] = "0123456789abcdef";
    for (char *p = s; *p; ++p)
    {
        if (hexval(*p) < 0 || (p > s && (hexval(p[-1]) >= 0 || p[-1] == ':'))) continue;
        unsigned char b[6];
        char *q = p;
        int g;
        for (g = 0; g < 6; ++g)
        {
            int v1 = hexval(q[0]);
            if (v1 < 0) break;
            int v2 = hexval(q[1]);
            int v = v2 >= 0 ? v1 * 16 + v2 : v1;
            q += v2 >= 0 ? 2 : 1;
            if (hexval(*q) >= 0) break; /* three hex digits: not a MAC group */
            b[g] = (unsigned char)v;
            if (g < 5)
            {
                if (*q != ':') break;
                ++q;
            }
        }
        if (g != 6 || q - p < 11) continue;
        unsigned int h = 2166136261u;
        for (int i = 0; i < 6; ++i) h = (h ^ b[i]) * 16777619u;
        char tag[11] = "<bss:0000>";
        tag[5] = hex[(h >> 12) & 15];
        tag[6] = hex[(h >> 8) & 15];
        tag[7] = hex[(h >> 4) & 15];
        tag[8] = hex[h & 15];
        memmove(p + 10, q, strlen(q) + 1); /* q - p >= 11: the line only gets shorter */
        memcpy(p, tag, 10);
        p += 9;
    }
}

/* MACs printed as three 16-bit words ("[AIC][MACIF]Connect 0 33c8:e9e5:7c1c", seen on the board 11-23) -> "<bss:*>". */
static void redact_mac_words(char *s)
{
    for (char *p = s; *p; ++p)
    {
        if (hexval(*p) < 0 || (p > s && (hexval(p[-1]) >= 0 || p[-1] == ':'))) continue;
        char *q = p;
        int g;
        for (g = 0; g < 3; ++g)
        {
            int d = 0;
            while (d < 4 && hexval(q[d]) >= 0) ++d;
            if (d < 1 || hexval(q[d]) >= 0) break;
            q += d;
            if (g < 2)
            {
                if (*q != ':') break;
                ++q;
            }
        }
        if (g != 3 || *q == ':' || q - p < 11) continue;
        memmove(p + 7, q, strlen(q) + 1);
        memcpy(p, "<bss:*>", 7);
        p += 6;
    }
}

static void redact_text(char *s, const char *secret)
{
    size_t n = secret ? strnlen(secret, 65) : 0;
    if (n < 2) return;
    for (char *p = strstr(s, secret); p; p = strstr(p + n, secret))
        memset(p, '*', n);
}

int __wrap_aicwf_log_printf(const char *fmt, ...)
{
    char log_buf[256];
    va_list ap;
    int r;
    if (!fmt) return 0;
    if (strstr(fmt, "RX EAPOL")) ++eapol_rx;
    const bool extended = window_thread != RT_NULL && window_thread == rt_thread_self();
    if (extended) window_thread = RT_NULL;
    if (has_any(fmt, deny_tokens) || (extended && trace_level == 1 && !has_any(fmt, allow_tokens)))
    {
        ++lines_denied;
        return 0;
    }
    va_start(ap, fmt);
    r = rt_vsnprintf(log_buf, sizeof(log_buf), fmt, ap);
    va_end(ap);
    if (r <= 0) return r;
    log_buf[sizeof(log_buf) - 1] = 0;
    redact_macs(log_buf);
    redact_mac_words(log_buf);
    redact_text(log_buf, redact_a);
    redact_text(log_buf, redact_b);
    ++lines_passed;
    rt_kprintf("%s", log_buf);
    return r;
}
