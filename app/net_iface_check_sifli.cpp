// bobo-sifli SF-NET (step 8): compile check of the step-8 interface on SiFli. Since the snapshot is feature/port
// 632e2566 (step 8 incl. OTA through bobo::ota) BoBo's shared sources call bobo::net / bobo::ota themselves; this
// translation unit still includes every <bobo/net*.h> and <bobo/ota.h> with the SiFli backends, pins what they
// resolve to, and instantiates the slot-level OTA calls as OtaUpdater, FirmwareFlasher and
// SdFirmwareUpdateActivity write them (83f8ca12; those three are not compiled on SiFli yet). No code or data.
#include <bobo/net.h>
#include <bobo/net_download.h>
#include <bobo/net_http.h>
#include <bobo/net_https.h>
#include <bobo/net_server.h>
#include <bobo/net_wifi.h>
#include <bobo/ota.h>

#include <type_traits>

static_assert(std::is_same_v<bobo::net::Lease, NetworkStartup::WifiLease>, "Lease is NetworkStartup's (SiFli too)");
static_assert(std::is_same_v<bobo::net::TlsClient, freeink::SecureClient>, "TlsClient = SecureClient on mbedTLS");
static_assert(std::is_same_v<bobo::net::HttpClient, freeink::SecureHttpClient>, "HttpClient = SecureHttpClient");
static_assert(std::is_same_v<bobo::net::wifi::Status, wl_status_t>, "Arduino's status values");
static_assert(std::is_same_v<bobo::net::https::Header, mcp::HttpHeader>, "https:: = mcp::http*");
static_assert(bobo::ota::kValid == 3 && bobo::ota::kPending == 2, "the A/B record's states");
static_assert(!std::is_copy_constructible_v<bobo::ota::Update>, "one Update per update");

// Call shapes the codemod produces (instantiated, never run).
[[maybe_unused]] static bool bobo_net_iface_shapes() {
  bobo::net::Lease lease(true, true);
  const bool up = lease.wait(1000) && bobo::net::online() && bobo::net::wifi::connected();
  (void)bobo::net::active();
  const auto id = bobo::net::wifi::events().onEvent([](arduino_event_id_t, arduino_event_info_t) {});
  bobo::net::wifi::removeEvent(id);
  (void)bobo::net::wifi::scan(true);
  (void)bobo::net::wifi::ssid(static_cast<uint8_t>(0));
  bobo::ota::Update u;
  return up && u.begin(0) == bobo::ota::kOk && bobo::ota::status().running == bobo::ota::Slot::A;
}

// port/ota 83f8ca12's calls, as written there (OtaUpdater.cpp, FirmwareFlasher.cpp, SdFirmwareUpdateActivity.cpp).
[[maybe_unused]] static bool bobo_ota_slot_shapes(const uint8_t* data, size_t len) {
  const bobo::ota::Partition* updatePartition = bobo::ota::nextPartition();
  bobo::ota::Handle otaHandle = 0;
  bobo::ota::Error esp_err = bobo::ota::beginWrite(updatePartition, bobo::ota::kSizeUnknown, &otaHandle);
  if (esp_err != bobo::ota::kOk) return false;
  if (bobo::ota::writeData(otaHandle, data, len) != bobo::ota::kOk) bobo::ota::abortWrite(otaHandle);
  esp_err = bobo::ota::endWrite(otaHandle);
  esp_err = bobo::ota::setBootPartition(updatePartition);
  (void)bobo::ota::errorName(esp_err);
  constexpr size_t SEC = bobo::ota::kEraseUnit;
  const bobo::ota::Partition* run = bobo::ota::runningPartition();
  uint16_t id = 0;
  if (bobo::ota::readRaw(run, 12, &id, sizeof(id)) != bobo::ota::kOk) return false;
  const bobo::ota::Partition* dest = bobo::ota::nextPartition();
  if (bobo::ota::eraseRaw(dest, 0, SEC) != bobo::ota::kOk) return false;
  if (bobo::ota::writeRaw(dest, 0, data, len) != bobo::ota::kOk) return false;
  return bobo::ota::switchBoot(dest) && dest->size > 0 && dest->address != 0 && dest->label[0] != 0;
}
