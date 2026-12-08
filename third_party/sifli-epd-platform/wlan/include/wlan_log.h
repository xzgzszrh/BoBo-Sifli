#ifndef EPD_WLAN_LOG_H
#define EPD_WLAN_LOG_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* AIC SDK logs start at WARN; verbose enables compiled-in INFO/VRB logs. */
void wlan_log_set_verbose(bool verbose);

/* bobo-sifli SF-WIFI join instrumentation (src/wlan_log.c): level 0 = as before, 1 = during a join the AIC
 * association / handshake INFO lines whose format names a join keyword, 2 = all of them (VERBOSE too). Formats that
 * can carry an SSID, passphrase or key material are never printed; MACs are hashed; the strings given to
 * wlan_log_set_redact are overwritten with '*' if they still appear. */
void wlan_log_set_trace(unsigned int level);
unsigned int wlan_log_trace(void);
void wlan_log_join_window(bool open);
void wlan_log_set_redact(const char *ssid, const char *passphrase);
void wlan_log_counters(unsigned int *passed, unsigned int *denied);
/* EAPOL frames the AIC host reported receiving (its "RX EAPOL" INFO line, counted during the join window). */
unsigned int wlan_log_eapol_rx(void);
/* v1713: the AIC library's wpa_supplicant, without its log (src/wlan_log.c, -Wl,--wrap in SConscript):
 * EAPOL-Key frames handed to the supplicant (wpa_sm_rx_eapol), and its "WRONG_KEY" verdicts (wpas_auth_failed:
 * the link dropped during the 4-way handshake of a PSK network). Counters only grow. */
unsigned int wlan_wpa_eapol_key_rx(void);
unsigned int wlan_wpa_wrong_key(void);
/* v1716: one connect attempt's handshake: message-1 count, and the attempt cut after m1_abort messages 1 without a
 * message 3 (0 = never; src/wlan_log.c). wlan_wpa_join_cuts counts the cuts made. */
void wlan_wpa_join_begin(int m1_abort);
void wlan_wpa_join_end(void);
unsigned int wlan_wpa_join_m1(void);
unsigned int wlan_wpa_join_cuts(void);

#ifdef __cplusplus
}
#endif

#endif
