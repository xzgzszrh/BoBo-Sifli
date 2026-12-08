// bobo-sifli SF-WIFI: join instrumentation for the SiFli Wi-Fi path (app/net/wifi_sifli.cpp, the platform's RT-WLAN
// adapter and radio layer in third_party/sifli-epd-platform/wlan). Every stage of a radio power-up, scan, join, DHCP
// and DNS is logged with timestamps, the driver's result codes, memory, power-management and SDIO counters.
// Lines start with "[WJ #<join id> +<ms since the join began> @<ms since boot>]"; the platform's own lines with
// "[WJA]". No SSID, passphrase or BSSID is ever printed: networks are identified by a 16-bit hash.
//
// Console: bobo_wifi [status | trace 0|1|2 | pm light|idle | keep 0|1 | prescan <ms> | join saved|missing|badpw [s]
//          | off] (app/net/wifi_trace_sifli.cpp).
#pragma once

#include <cstdint>

namespace wifitrace {

// A new trace (a join; `what` says who asked). Prints the header: memory, battery/USB, rt_pm, counters.
void begin(const char* what);
uint32_t id();
uint32_t sinceMs();  // since begin()
void line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// Memory, power management, SDIO and AIC-log counters (differences since begin()).
void snapshot(const char* tag);
// snapshot + the thread list: on every failed join / unexpected drop.
void failure(const char* why);
// The join ended (ok or not): closes the AIC log window, prints the one-line summary.
void end(bool ok, const char* how);
bool active();

// 16-bit FNV-1a of a name / address, for logs.
uint16_t hash(const void* p, unsigned n);

// Experiment switches (defaults = the behaviour of v1214).
int level();             // 0 = only [WJ] lines, 1 = + filtered AIC INFO during a join (default), 2 = + AIC VERBOSE
bool pmIdleWhileOn();    // true: while the module is powered the system may idle but not LIGHT-sleep (default false)
bool keepPowered();      // true: WiFi.mode(OFF) leaves the module powered and its driver open (default false)
uint32_t preScanDelayMs();  // wait this long after the radio came up before the first scan (default 0)
// true: join the way the vendor's wlan_service does - rt_wlan_connect_adv() with the SSID only, no scan of ours first
// (the driver's aic_wifi_start_sta() looks for the AP itself) (default false)
bool directJoin();
int rescans();          // our scan did not see the AP: scan again up to this many times (default 0)
bool fallbackDirect();  // ... and then join directly (driver searches) instead of failing (default false)
// v1708 fixes (on by default, switchable for A/B): reuse a scan of the last 15 s; letter-case fallback (one AP);
// connect retries; power-up off the UI thread.
bool reuseScan();
bool caseFallback();
int connectRetries();
bool asyncRadio();
bool reapThreads();  // v1718: free the AIC driver's ended threads after radio off / before radio on (default on)
int m1Abort();      // v1716: cut a connect attempt at the n-th message 1 without a message 3 (default 3, 0 = off)
bool probeSaved();  // v1709: wildcard scans also probe for the target / a saved name (default on)
uint32_t radioUpAtMs();     // when the radio last came up (0 = off)
void noteRadioUp(bool up);

}  // namespace wifitrace
