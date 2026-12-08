// bobo-sifli SF-NET (step 8): network/WifiDiag.h for SiFli. The ESP32 file tunes the S31's esp_wifi station
// (TX cap, 802.11b/g/n, static RX buffers, block-ack window); none of that exists on the AIC8800 through RT-WLAN,
// so the station settings are the driver's and applyStation() has nothing to apply. What NetworkStartup reads:
//   directMs      a direct join (remembered AP/channel) that has not associated by then scans instead. ESP32: 5 s.
//                 SiFli: 8 s - the join itself runs a channel scan first (RT-WLAN needs the AP's security from a
//                 scan), measured ~1-3 s before association starts.
//   dhcpKickMs    0 (lwIP's DHCP client retries by itself; no restart hook through RT-WLAN).
//   keep          1 (a failed direct join keeps the station: the module stays up, no firmware reload).
//   associatedForMs()  since RT-WLAN reported the association (app/net/wifi_sifli.cpp).
#include <network/WifiDiag.h>

#include <cstdio>

extern "C" uint32_t bobo_wifi_associated_ms(void);

namespace wifidiag {
namespace {
Knobs g_knobs = {
    /*txCap*/ 0, /*proto*/ 0, /*ps*/ 0, /*staticRx*/ -1, /*ampduRx*/ -1, /*rxBaWin*/ -1,
    /*directMs*/ 8000, /*dhcpKickMs*/ 0, /*probeWaitMs*/ 15000, /*hook*/ 0, /*sync*/ 0, /*keep*/ 1,
};
}  // namespace

Knobs knobs() { return g_knobs; }
void setKnobs(const Knobs& k) { g_knobs = k; }
std::string describe() {
  char b[96];
  snprintf(b, sizeof(b), "sifli: directMs=%d dhcpKickMs=%d keep=%d (station settings are the AIC driver's)",
           g_knobs.directMs, g_knobs.dhcpKickMs, g_knobs.keep);
  return b;
}
void begin() {}
void applyStation(const char*) {}
void markJoin(const char*) {}
uint32_t associatedForMs() { return bobo_wifi_associated_ms(); }
void kickDhcp() {}

}  // namespace wifidiag
