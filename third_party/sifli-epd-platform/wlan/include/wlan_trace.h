#ifndef EPD_WLAN_TRACE_H
#define EPD_WLAN_TRACE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* bobo-sifli SF-WIFI join instrumentation: counters kept by the platform's radio layer (src/wlan_radio_power.c,
 * src/wlan_rt_adapter.c). Monotonic since boot; the join trace prints differences. */
struct wlan_trace_counters
{
    uint32_t sdio_requests;  /* module-host CMD52/CMD53 requests seen by the SDIO guard */
    uint32_t sdio_failed;    /* ... that ended with a command/data error */
    uint32_t sdio_retried;   /* ... that needed a retry inside the RT-Thread core */
    uint32_t sdio_blocked;   /* ... refused because the bus was sealed (module powered down) */
    uint32_t aic_events;     /* AIC host events (join/leave/disconnect ...) */
    uint32_t sta_disconnects;
    uint32_t radio_opens, radio_open_fail;
    uint32_t last_open_ms, last_reselect_ms, last_fw_ms;
    int32_t last_open_rc, last_reselect_rc;
    uint32_t scans, scan_last_ms, scan_last_raw, scan_last_matched;
    int32_t scan_last_rc;
    uint32_t joins, join_last_ms;
    int32_t join_last_rc, join_last_status;
};
void wlan_trace_get(struct wlan_trace_counters *out);

/* Experiment (task 3): when non-zero, a join that knows its AP's channel (rt_wlan_connect after a scan) tells the
 * driver (set_sta_connect_chan_num: wlan_start_sta -> get_sta_connect_chan_freq), so its own supplicant scan looks
 * at that channel only. Default 1 since v1715 (was 0 = v1214 behaviour; board numbers in wlan_radio_power.c). */
extern volatile int wlan_trace_chan_hint;

/* v1709 (A missing from plain scans, board 11-23): when set, a scan without an SSID filter probes for this name
 * too (the driver's super-scan: probe requests carry the SSID, so an AP that only answers probes for its own name -
 * a hidden one - is reported) and still reports every AP it heard. Empty = plain wildcard scan. Set/cleared by
 * app/net/wifi_sifli.cpp around its scans; read by src/wlan_rt_adapter.c. */
extern char wlan_scan_probe_ssid[33];

/* v1711: a second name for the same scan, and how the names go out: 2 (default) = the name(s) and the wildcard in
 * one scan request (the D40-N request carries up to three SSIDs), 1 = v1709: the one name alone through the driver's
 * super-scan (no wildcard probe in that request), 0 = names ignored (plain wildcard scan). */
extern char wlan_scan_probe_ssid2[33];
extern volatile int wlan_scan_probe_mode;

#ifdef __cplusplus
}
#endif

#endif
