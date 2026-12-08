// bobo-sifli SF-INT: the SiFli device identity and its one-time card migration.
//
// ESP32 reads its factory MAC (eFuse) for three things BoBo cares about: the BoBo Cloud hardware ID
// (bobocloud::hardwareId() = "bobo-" + the station MAC), the XiaoZhi device ID / network host name, and the key of
// ObfuscationUtils (the stored Wi-Fi passwords, *_obf settings, app state, the WeRead session are XOR-ed with it).
// Until now SiFli answered esp_read_mac() with one fixed address, 02:B0:B0:51:F1:57, on every board - every SiFli
// board would have had the same cloud hardware ID. Now:
//   - the address is per chip: bobo::sys::efuse_mac() (the 128-bit eFuse chip UID folded to 48 bits, locally
//     administered, unicast; hal/sifli/sys_backend.cpp). ESP32's offsets for the other interfaces are kept
//     (SoftAP +1, BT +2, Ethernet +3 on the last byte). Without a readable UID the old fixed address stays.
//   - the card's obfuscated values, written with the old fixed key, are re-keyed once, before any store loads them
//     (app/bobo_app_sifli.cpp calls migrateIdentity() right after the card is mounted): base64 -> XOR old key ->
//     XOR new key -> base64, in place (temp file + replace). Plaintext never leaves RAM and is never logged.
//     Covered: every "<name>_obf" string in /.bobo/*.json (wifi.json password_obf - checked against its
//     password_crc32 -, settings.json <key>_obf, koreader.json key_obf, PersistableStore password_obf ...), the
//     "values" of /.bobo/apps/<id>/state.json, the WeRead session files (whole-file, "WRA1\n" magic checked).
//   - /.bobo/sifli-id.json records which chip's key the card's values are in ({"v":1,"id":"<FNV-32 of the key>"};
//     the key itself is not written). Present with this chip's id: nothing to do. Present with another id: the card
//     came from another SiFli board - its values cannot be decoded here (as an ESP32 card moved between devices);
//     left alone.
#include <ArduinoJson.h>
#include <CredentialIntegrity.h>
#include <Logging.h>
#include <SdPaths.h>
#include <bobo/kv_store.h>
#include <bobo/storage.h>
#include <bobo/sys.h>
#include <esp_mac.h>
#include <finsh.h>
#include <mbedtls/base64.h>
#include <rtthread.h>

#include <WifiCredentialStore.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "bobo_app_sifli.h"
#include "network/BoBoCloud.h"

namespace {

constexpr uint8_t kLegacy[6] = {0x02, 0xB0, 0xB0, 0x51, 0xF1, 0x57};  // what every SiFli board reported before
constexpr const char* kMarker = BOBO_SD_DATA_DIR "/sifli-id.json";
constexpr const char* kTag = "ID";

bool g_macReady = false;
uint8_t g_mac[6];
bool g_fromUid = false;
// SF-USERFIX (11-23): values with nothing to check them against (app state "values", *_obf without a checksum) are
// re-keyed only on a card that shows it was written by an old SiFli image - at least one value that checks out under
// the old fixed key (a wifi.json password_crc32, a WeRead session's "WRA1\n"). A card from an ESP32 BoBo (the user
// moved one into the SiFli board on 11-23) holds values in that ESP32's own key: blindly re-keyed they would be
// garbage when the card goes back to the ESP32. Such a card is left as it is (as an ESP32 card moved between ESP32s).
bool g_rekeyUnverified = false;

void ensureMac() {
  if (g_macReady) return;
  const uint64_t v = bobo::sys::efuse_mac();
  if (v) {
    for (int i = 0; i < 6; ++i) g_mac[i] = static_cast<uint8_t>(v >> (8 * i));
    g_fromUid = true;
  } else {
    memcpy(g_mac, kLegacy, 6);
  }
  g_macReady = true;
}

uint32_t fnv32(const uint8_t* p, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
  return h;
}

// wifi.json password_crc32 = the shared credential_integrity::crc32 of the plaintext.
uint32_t crc32(const std::string& s) { return credential_integrity::crc32(s); }

bool b64decode(const char* in, std::string& out) {
  const size_t n = strlen(in);
  size_t len = 0;
  int r = mbedtls_base64_decode(nullptr, 0, &len, reinterpret_cast<const unsigned char*>(in), n);
  if (r != 0 && r != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL) return false;
  out.assign(len, '\0');
  if (len == 0) return true;
  r = mbedtls_base64_decode(reinterpret_cast<unsigned char*>(&out[0]), len, &len,
                            reinterpret_cast<const unsigned char*>(in), n);
  if (r != 0) return false;
  out.resize(len);
  return true;
}

std::string b64encode(const std::string& in) {
  size_t len = 0;
  mbedtls_base64_encode(nullptr, 0, &len, reinterpret_cast<const unsigned char*>(in.data()), in.size());
  std::string out(len, '\0');
  if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(&out[0]), len, &len,
                            reinterpret_cast<const unsigned char*>(in.data()), in.size()) != 0)
    return std::string();
  out.resize(len);  // without the terminating NUL mbedtls counts
  return out;
}

void xorKey(std::string& s, const uint8_t* key) {
  for (size_t i = 0; i < s.size(); ++i) s[i] = static_cast<char>(s[i] ^ key[i % 6]);
}

void wipe(std::string& s) {
  volatile char* p = s.empty() ? nullptr : &s[0];
  for (size_t i = 0; p && i < s.size(); ++i) p[i] = 0;
  s.clear();
}

// One obfuscated value from the old key to the new one. `check` (optional) gets the plaintext to validate it.
template <class Check>
bool rekey(const char* encoded, std::string& out, const uint8_t* oldKey, const uint8_t* newKey, Check&& check) {
  std::string plain;
  if (!b64decode(encoded, plain)) return false;
  xorKey(plain, oldKey);
  const bool ok = check(plain);
  if (ok) {
    xorKey(plain, newKey);
    out = b64encode(plain);
  }
  wipe(plain);
  return ok && !out.empty();
}

struct Counts {
  int files = 0, values = 0, skipped = 0, failed = 0;
};

bool writeAtomically(const char* path, const std::string& text) {
  const std::string tmp = std::string(path) + ".idtmp";
  if (!bobo::storage::writeFile(tmp.c_str(), String(text.c_str()))) return false;
  return bobo::storage::replaceFile(tmp.c_str(), path);
}

// Every "<name>_obf" string member anywhere in the document; wifi.json entries are checked against password_crc32.
int rekeyObfMembers(JsonVariant v, const uint8_t* oldKey, const uint8_t* newKey, Counts& c) {
  int n = 0;
  if (v.is<JsonArray>()) {
    for (JsonVariant e : v.as<JsonArray>()) n += rekeyObfMembers(e, oldKey, newKey, c);
    return n;
  }
  if (!v.is<JsonObject>()) return 0;
  JsonObject o = v.as<JsonObject>();
  for (JsonPair kv : o) {
    const char* key = kv.key().c_str();
    const size_t kl = strlen(key);
    if (kl > 4 && !strcmp(key + kl - 4, "_obf") && kv.value().is<const char*>()) {
      const char* enc = kv.value().as<const char*>();
      if (!enc || !enc[0]) continue;
      const bool hasCrc = !strcmp(key, "password_obf") && o["password_crc32"].is<uint32_t>();
      const uint32_t want = hasCrc ? o["password_crc32"].as<uint32_t>() : 0;
      std::string out;
      if (rekey(enc, out, oldKey, newKey,
                [&](const std::string& p) { return hasCrc ? crc32(p) == want : g_rekeyUnverified; })) {
        kv.value().set(out);
        ++n;
      } else {
        ++c.skipped;  // not in the old key (or corrupt): left as it was
      }
    } else if (kv.value().is<JsonObject>() || kv.value().is<JsonArray>()) {
      n += rekeyObfMembers(kv.value(), oldKey, newKey, c);
    }
  }
  return n;
}

void migrateJson(const char* path, bool appState, const uint8_t* oldKey, const uint8_t* newKey, Counts& c) {
  std::string text;
  if (!bobo::storage::exists(path) || !bobo::storage::readFileToString(kTag, path, 256 * 1024, text)) return;
  JsonDocument doc;
  if (deserializeJson(doc, text)) return;  // not JSON: not ours to touch
  int n = 0;
  if (appState) {
    JsonObject values = doc["values"].as<JsonObject>();
    for (JsonPair kv : values) {
      const char* enc = kv.value() | "";
      if (!enc[0]) continue;
      std::string out;
      if (rekey(enc, out, oldKey, newKey, [](const std::string&) { return g_rekeyUnverified; })) {
        kv.value().set(out);
        ++n;
      }
    }
  } else {
    n = rekeyObfMembers(doc.as<JsonVariant>(), oldKey, newKey, c);
  }
  wipe(text);
  if (!n) return;
  std::string outText;
  serializeJson(doc, outText);
  if (writeAtomically(path, outText)) {
    ++c.files;
    c.values += n;
    LOG_INF(kTag, "re-keyed %d value(s) in %s", n, path);
  } else {
    ++c.failed;
    LOG_ERR(kTag, "could not rewrite %s (left in the old key)", path);
  }
  wipe(outText);
}

void migrateWholeFile(const char* path, const char* magic, const uint8_t* oldKey, const uint8_t* newKey, Counts& c) {
  std::string text;
  if (!bobo::storage::exists(path) || !bobo::storage::readFileToString(kTag, path, 64 * 1024, text)) return;
  std::string out;
  const size_t ml = strlen(magic);
  if (!rekey(text.c_str(), out, oldKey, newKey,
             [&](const std::string& p) { return p.size() >= ml && !p.compare(0, ml, magic); })) {
    ++c.skipped;
    wipe(text);
    return;
  }
  wipe(text);
  if (writeAtomically(path, out)) {
    ++c.files;
    ++c.values;
    LOG_INF(kTag, "re-keyed %s", path);
  } else {
    ++c.failed;
  }
  wipe(out);
}

// The names are collected first and every handle closed before `fn` runs: openNextFile() opens each entry (Arduino SD
// semantics), and FAT refuses to unlink/rename an open file (v1208 first boot: "could not rewrite /.bobo/wifi.json").
void forEachEntry(const char* dir, bool wantDirs, const std::function<void(const std::string&)>& fn) {
  std::vector<std::string> paths;
  {
    bobo::storage::File d = bobo::storage::open(dir);
    if (!d || !d.isDirectory()) return;
    for (bobo::storage::File e = d.openNextFile(); e; e = d.openNextFile()) {
      char name[96];
      if (!e.getName(name, sizeof(name))) continue;
      if (e.isDirectory() == wantDirs) paths.push_back(std::string(dir) + "/" + name);
    }
  }
  for (const auto& p : paths) fn(p);
}

std::string idString(const uint8_t* key) {
  char s[12];
  snprintf(s, sizeof(s), "%08lx", static_cast<unsigned long>(fnv32(key, 6)));
  return s;
}

// ---- wifi.json guard (v1211) --------------------------------------------------------------------------------------
// Compatibility: an image without this file (master before a2d8249) still reads the card with the old fixed
// key. WifiCredentialStore::fromJson() then finds a checksum mismatch, drops the password as "corrupted" and re-saves
// wifi.json at once (ARC-MENU v1008, 22:38-22:44: wifi.json 203 B -> 98 B, the saved network gone). Every start:
//   - a credential that only checks out under the old fixed key (typed in while such an image ran) is put into this
//     chip's key;
//   - this chip's checked credentials are kept in /.bobo/sifli-wifi.keep (the same obfuscated form as wifi.json);
//   - when wifi.json lost them the way such an image does it (no credential left while the last-connected network is
//     still named, or credentials it wrote in the old key), the kept ones are put back. Forgetting a network on the
//     Wi-Fi page clears the last-connected name too, so a forgotten network is not brought back; once no network is
//     saved any more the keep file is removed.
constexpr const char* kWifiKeep = BOBO_SD_DATA_DIR "/sifli-wifi.keep";  // v1211 card copy: moved into KV once
constexpr size_t kMaxNetworks = 8;  // WifiCredentialStore::MAX_NETWORKS
// SF-WIFI v1702 (U15): the keep copy lives in the internal flash (KV "sifli_id"/"wifi_keep", LittleFS on NOR), not on
// the card. It is the set of networks last SAVED by an image with this file - updated after every wifi.json save
// (bobo_sifli_wifi_saved(), called by the SiFli storage backend) - so it survives what took the networks off the card:
// an image without the per-chip key re-saving wifi.json without them (11-22 22:38), an interrupted save, a card
// replaced by another one. Forgetting a network on the Wi-Fi page saves wifi.json without it, so the keep copy forgets
// it too and it is not brought back. Same obfuscated form as wifi.json (this chip's key); nothing is printed.
constexpr const char* kKeepNs = "sifli_id";
constexpr const char* kKeepKey = "wifi_keep";
bool g_cardOurs = false;  // the card's values are in this chip's key (marker matches or migration just done)

// The plaintext of one wifi.json credential under `key`, if its password_len and password_crc32 check out.
bool credPlain(JsonObjectConst o, const uint8_t* key, std::string& plain) {
  const char* enc = o["password_obf"] | "";
  if (!enc[0] || !o["password_crc32"].is<uint32_t>()) return false;
  if (!b64decode(enc, plain)) return false;
  xorKey(plain, key);
  const JsonVariantConst len = o["password_len"];
  const bool lenOk = len.isNull() || (len.is<size_t>() && len.as<size_t>() == plain.size());
  if (lenOk && crc32(plain) == o["password_crc32"].as<uint32_t>()) return true;
  wipe(plain);
  return false;
}

bool credOk(JsonObjectConst o, const uint8_t* key) {
  std::string p;
  const bool ok = credPlain(o, key, p);
  wipe(p);
  return ok;
}

bool hasSsid(JsonArrayConst arr, const char* ssid) {
  for (JsonObjectConst o : arr)
    if (!strcmp(o["ssid"] | "", ssid)) return true;
  return false;
}

// A network with this name that checks out under this chip's key.
bool hasValidSsid(JsonArrayConst arr, const char* ssid) {
  for (JsonObjectConst o : arr)
    if (!strcmp(o["ssid"] | "", ssid) && credOk(o, g_mac)) return true;
  return false;
}

bool readKeep(std::string& out) {
  bobo::storage::kv::Store s;
  if (!s.begin(kKeepNs, true)) return false;
  out = s.getString(kKeepKey, "");
  s.end();
  return !out.empty();
}

bool writeKeep(const std::string& text) {
  bobo::storage::kv::Store s;
  if (!s.begin(kKeepNs, false)) return false;
  const bool ok = s.putString(kKeepKey, text.c_str()) > 0;
  s.end();
  return ok;
}

void dropKeep() {
  bobo::storage::kv::Store s;
  if (!s.begin(kKeepNs, false)) return;
  if (s.isKey(kKeepKey)) s.remove(kKeepKey);
  s.end();
}

// The keep copy for `doc`: its networks valid under this chip's key and its last-connected name. Empty = none valid.
std::string keepFor(JsonDocument& doc) {
  JsonDocument nk;
  nk["v"] = 2;
  nk["last"] = doc["lastConnectedSsid"] | "";
  JsonArray ka = nk["credentials"].to<JsonArray>();
  for (JsonObjectConst o : doc["credentials"].as<JsonArrayConst>())
    if (credOk(o, g_mac)) ka.add(o);
  std::string nt;
  if (ka.size()) serializeJson(nk, nt);
  return nt;
}

// Every start, before any store reads the card (migrateIdentity):
//   1. a save cut between unlink and rename (storage backend, FAT) left only wifi.json.tmp: it becomes wifi.json;
//   2. credentials only valid under the old fixed key (typed in on an image without this file) -> this chip's key;
//   3. every network of the keep copy that wifi.json lacks (no entry with that name valid here) is put back -
//      also when the card has no wifi.json at all (a new card);
//   4. the keep copy is refreshed from the result.
void guardWifi() {
  const uint32_t t0 = rt_tick_get();
  const char* path = sdpaths::kWifiFile;
  const std::string tmpPath = std::string(path) + ".tmp";
  if (!bobo::storage::exists(path) && bobo::storage::exists(tmpPath.c_str())) {
    std::string t;
    JsonDocument d;
    const bool ok = bobo::storage::readFileToString(kTag, tmpPath.c_str(), 16 * 1024, t) && !deserializeJson(d, t) &&
                    bobo::storage::replaceFile(tmpPath.c_str(), path);
    wipe(t);
    rt_kprintf("BOBO_ID wifi: wifi.json %s from an interrupted save\n", ok ? "recovered" : "NOT recovered");
  }
  std::string text;
  JsonDocument doc;
  const bool have = bobo::storage::exists(path) && bobo::storage::readFileToString(kTag, path, 16 * 1024, text) &&
                    !deserializeJson(doc, text);
  wipe(text);
  if (bobo::storage::exists(path) && !have) {
    // Not JSON: WifiCredentialStore cannot read it either. Keep it aside (never deleted) and start from the keep copy.
    const std::string bad = std::string(path) + ".bad";
    bobo::storage::remove(bad.c_str());
    const bool moved = bobo::storage::rename(path, bad.c_str());
    rt_kprintf("BOBO_ID wifi: wifi.json unreadable, %s\n", moved ? "kept as wifi.json.bad" : "could not be moved");
    if (!moved) return;
  }
  if (!have) {
    doc.clear();
    doc["lastConnectedSsid"] = "";
    doc["credentials"].to<JsonArray>();
  }

  int valid = 0, healed = 0;
  for (JsonObject o : doc["credentials"].as<JsonArray>()) {
    if (credOk(o, g_mac)) {
      ++valid;
      continue;
    }
    if (!credOk(o, kLegacy)) continue;  // corrupt under both keys: WifiCredentialStore drops it, as on ESP32
    const uint32_t want = o["password_crc32"].as<uint32_t>();
    std::string out;
    if (rekey(o["password_obf"].as<const char*>(), out, kLegacy, g_mac,
              [&](const std::string& p) { return crc32(p) == want; })) {
      o["password_obf"].set(out);
      ++healed;
      ++valid;
    }
    wipe(out);
  }

  std::string keepText;
  JsonDocument keep;
  bool haveKeep = readKeep(keepText) && !deserializeJson(keep, keepText);
  bool keepFromCard = false;
  if (!haveKeep && bobo::storage::exists(kWifiKeep)) {
    wipe(keepText);
    haveKeep = bobo::storage::readFileToString(kTag, kWifiKeep, 16 * 1024, keepText) && !deserializeJson(keep, keepText);
    keepFromCard = haveKeep;
  }
  int restored = 0;
  if (haveKeep) {
    JsonArray creds = doc["credentials"].as<JsonArray>();
    for (JsonObjectConst k : keep["credentials"].as<JsonArrayConst>()) {
      const char* ssid = k["ssid"] | "";
      if (!ssid[0] || hasValidSsid(creds, ssid) || !credOk(k, g_mac)) continue;
      for (size_t i = creds.size(); i-- > 0;)  // an invalid entry of that name goes (WifiCredentialStore drops it)
        if (!strcmp(creds[i]["ssid"] | "", ssid)) creds.remove(i);
      if (creds.size() >= kMaxNetworks) break;
      creds.add(k);
      ++restored;
    }
    const char* last = doc["lastConnectedSsid"] | "";
    const char* keptLast = keep["last"] | "";
    if (restored && !last[0] && keptLast[0] && hasValidSsid(creds, keptLast)) doc["lastConnectedSsid"] = keptLast;
  }
  if (healed || restored) {
    std::string outText;
    serializeJson(doc, outText);
    const bool ok = writeAtomically(path, outText);
    wipe(outText);
    rt_kprintf("BOBO_ID wifi: %d credential(s) re-keyed from the old fixed key, %d put back from the keep copy (%s)\n",
               healed, restored, ok ? "saved" : "NOT saved");
    if (!ok) {
      wipe(keepText);
      return;
    }
  }
  const std::string nt = keepFor(doc);
  int kept = 0;
  if (!nt.empty()) {
    JsonDocument kd;
    if (!deserializeJson(kd, nt)) kept = static_cast<int>(kd["credentials"].size());
    if (nt != keepText || keepFromCard) {
      if (!writeKeep(nt)) LOG_ERR(kTag, "could not write the keep copy");
    }
  } else if (haveKeep && !keepFromCard) {
    dropKeep();  // nothing valid is saved and nothing could be put back
  }
  if (keepFromCard && kept) bobo::storage::remove(kWifiKeep);  // moved into the internal flash
  wipe(keepText);
  LOG_DBG(kTag, "wifi guard: %d ok, %d re-keyed, %d put back, keep %d, %lu ms", valid, healed, restored, kept,
          static_cast<unsigned long>(rt_tick_get() - t0));
}

}  // namespace

// Called by the SiFli storage backend after every successful write of /.bobo/wifi.json (hal/sifli/storage_backend.cpp):
// the keep copy follows what WifiCredentialStore saved - a network added, its passphrase changed, one forgotten.
// A file whose credentials do not check out under this chip's key (a card of another board) leaves it alone.
extern "C" void bobo_sifli_wifi_saved(void) {
  if (!g_fromUid || !g_cardOurs) return;
  std::string text;
  JsonDocument doc;
  if (!bobo::storage::readFileToString(kTag, sdpaths::kWifiFile, 16 * 1024, text) || deserializeJson(doc, text)) {
    wipe(text);
    return;
  }
  wipe(text);
  const size_t total = doc["credentials"].size();
  const std::string nt = keepFor(doc);
  if (!nt.empty()) {
    std::string old;
    readKeep(old);
    if (old != nt && !writeKeep(nt)) LOG_ERR(kTag, "could not update the keep copy");
    wipe(old);
  } else if (total == 0) {
    dropKeep();  // every network forgotten on the Wi-Fi page
  }
}

namespace {

// ---- BoBo Cloud device token guard (v1214) ------------------------------------------------------------------------
// BoBoCloud.cpp keeps the device token it was issued (and the account fields) in KV "bobo", which lives in the NOR
// settings store and survives every firmware change. A token speaks for the hardware ID it was issued to: a board
// run of 11-22 22:28 booted SF-INT v1208 in its fallback (old fixed address) and checked in as the ID every old
// SiFli board shared ("device token issued" in its settings log). With this chip's address that
// token would keep speaking for the shared ID - and a sign-in would bind the account to it. So the ID a token is for
// is recorded next to it (KV "sifli_id"/"tok_hw"); on a per-chip start, a token whose record is missing or names
// another ID is dropped together with the account fields BoBoCloud keeps with it (the update channel stays), and the
// next check-in registers this chip's ID. Nothing is printed but the fact (no token, no ID).
constexpr const char* kCloudNs = "bobo";  // BoBoCloud.cpp NVS_NAMESPACE and its keys
constexpr const char* kCloudKeys[] = {"token", "bound", "owner", "avatar", "avatarDl", "ownerId", "ownerUser"};
constexpr const char* kIdNs = "sifli_id";
constexpr const char* kTokHw = "tok_hw";

void cloudTokenGuard() {
  const std::string hw = bobocloud::hardwareId();
  std::string recorded, token;
  {
    bobo::storage::kv::Store s;
    if (s.begin(kIdNs, true)) {
      recorded = s.getString(kTokHw, "").c_str();
      s.end();
    }
  }
  if (recorded == hw) return;  // the token (if any) was issued to this chip's ID
  {
    bobo::storage::kv::Store c;
    if (c.begin(kCloudNs, true)) {
      token = c.getString("token", "").c_str();
      c.end();
    }
  }
  int dropped = 0;
  if (!token.empty()) {
    bobo::storage::kv::Store c;
    if (c.begin(kCloudNs, false)) {
      for (const char* k : kCloudKeys)
        if (c.isKey(k) && c.remove(k)) ++dropped;
      c.end();
    }
  }
  wipe(token);
  bobo::storage::kv::Store s;
  const bool ok = s.begin(kIdNs, false) && s.putString(kTokHw, hw.c_str()) > 0;
  if (ok) s.end();
  if (dropped || !ok)
    rt_kprintf("BOBO_ID cloud: a device token issued to another hardware ID was dropped (%d key(s)); record %s\n",
               dropped, ok ? "written" : "NOT written");
}

// ---- bobo_id wifi-rescue [restore] [clusters] (v1211) -------------------------------------------------------------
// FAT leaves a deleted or replaced file's data in its clusters until they are allocated again, and FatFs allocates
// forward from its last-allocated hint (FSInfo), so earlier copies of wifi.json (every save writes a new file; the
// migration's wifi.json.pre-id / .idtmp were deleted on 11-22 22:38) usually sit below that hint. Read-only: the
// first sector of each cluster in [hint - clusters, hint + 512] is checked for wifi.json's start; every credential in
// such a copy that checks out (password_len + password_crc32) under this chip's key or the old fixed one is a
// candidate. With `restore`, a network that is not saved now and has exactly one candidate password is added through
// WIFI_STORE (saved in this chip's key). Nothing secret is printed: SSIDs only as length + hash, no passwords.
struct RescueArgs {
  bool restore;
  uint32_t span;
  int guardTest;  // 0 = rescue, 1 = guard-test drop, 2 = guard-test legacy
};

uint32_t rd32(const uint8_t* p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

void wifiRescue(const RescueArgs& a) {
  struct Found {
    std::string ssid, pw;
    int copies;
  };
  const uint32_t t0 = rt_tick_get();
  // The whole card (hal/sifli/usb_drive_backend.cpp). Opened with the flag the FAT mount already holds it with (a
  // driver without open() would otherwise have its open_flag replaced); only rt_device_read is called.
  // SF-WIFI v1702: the card's block device is registered STANDALONE (SDK block_dev.c), so while the FAT mount holds it
  // open rt_device_open() answers -RT_EBUSY (device.c) - v1214's "card block device not available" (int\52). Reads
  // only need it open by someone (ref_count > 0): use the mount's open; open it ourselves only when it is unmounted.
  rt_device_t dev = rt_device_find("sd1");
  bool opened = false;
  if (dev && dev->ref_count == 0) {
    if (rt_device_open(dev, RT_DEVICE_OFLAG_RDONLY) == RT_EOK) opened = true;
    else dev = nullptr;
  }
  if (!dev) {
    rt_kprintf("BOBO_ID wifi-rescue: card block device not available\n");
    return;
  }
  uint8_t* buf = static_cast<uint8_t*>(rt_malloc_align(1024 + 32, 32));  // SRAM, DMA-safe
  std::vector<Found> found;
  int copies = 0, readErrors = 0;
  uint32_t scanned = 0, lo = 0, hi = 0, hint = 0, part = 0, spc = 0;
  const char* why = nullptr;
  auto rd = [&](uint32_t sector, uint32_t n) { return rt_device_read(dev, sector, buf, n) == n; };
  do {
    if (!buf) { why = "no memory"; break; }
    if (!rd(0, 1) || buf[510] != 0x55 || buf[511] != 0xAA) { why = "no boot sector"; break; }
    if (memcmp(buf + 82, "FAT32", 5)) {
      part = rd32(buf + 0x1C6);  // MBR, first partition
      if (!part || !rd(part, 1)) { why = "no partition"; break; }
    }
    if (memcmp(buf + 82, "FAT32", 5) || rd16(buf + 11) != 512 || !buf[13]) { why = "not FAT32 with 512 B sectors"; break; }
    spc = buf[13];
    const uint32_t rsvd = rd16(buf + 14), fats = buf[16], fatSz = rd32(buf + 36), total = rd32(buf + 32);
    const uint32_t fsInfo = rd16(buf + 48);
    const uint32_t dataStart = part + rsvd + fats * fatSz;
    const uint32_t clusters = (total - rsvd - fats * fatSz) / spc + 2;
    if (fsInfo && rd(part + fsInfo, 1) && rd32(buf) == 0x41615252 && rd32(buf + 484) == 0x61417272)
      hint = rd32(buf + 492);
    if (hint < 2 || hint >= clusters) hint = clusters - 1;
    hi = hint + 512 < clusters ? hint + 512 : clusters - 1;
    lo = hint > a.span + 2 ? hint - a.span : 2;
    static const char kHead[] = "{\"lastConnectedSsid\":\"";
    for (uint32_t c = hi; c >= lo; --c) {
      const uint32_t s = dataStart + (c - 2) * spc;
      ++scanned;
      if (!rd(s, 1)) {
        ++readErrors;
        continue;
      }
      if (memcmp(buf, kHead, sizeof(kHead) - 1)) continue;
      if (spc > 1 && !rd(s, 2)) continue;
      const size_t n = spc > 1 ? 1024 : 512;
      buf[n] = 0;
      const void* nul = memchr(buf, 0, n);
      const size_t len = nul ? static_cast<const uint8_t*>(nul) - buf : n;
      JsonDocument d;
      if (deserializeJson(d, reinterpret_cast<const char*>(buf), len)) continue;
      ++copies;
      for (JsonObjectConst o : d["credentials"].as<JsonArrayConst>()) {
        std::string pw;
        if (!credPlain(o, g_mac, pw) && !credPlain(o, kLegacy, pw)) continue;
        const char* ssid = o["ssid"] | "";
        bool dup = false;
        for (auto& f : found)
          if (f.ssid == ssid && f.pw == pw) {
            ++f.copies;
            dup = true;
            break;
          }
        if (!dup) found.push_back({ssid, pw, 1});
        wipe(pw);
      }
      memset(buf, 0, 1024);
    }
  } while (false);
  if (buf) {
    memset(buf, 0, 1024);
    rt_free_align(buf);
  }
  if (opened) rt_device_close(dev);
  if (why) {
    rt_kprintf("BOBO_ID wifi-rescue: %s\n", why);
    return;
  }
  rt_kprintf("BOBO_ID wifi-rescue: FAT32 at sector %lu, %lu sectors/cluster, hint %lu, scanned %lu clusters (%lu..%lu, "
             "%d read errors) in %lu ms: %d copies of wifi.json\n",
             static_cast<unsigned long>(part), static_cast<unsigned long>(spc), static_cast<unsigned long>(hint),
             static_cast<unsigned long>(scanned), static_cast<unsigned long>(lo), static_cast<unsigned long>(hi),
             readErrors, static_cast<unsigned long>(rt_tick_get() - t0), copies);
  std::vector<std::string> ssids;
  for (const auto& f : found)
    if (std::find(ssids.begin(), ssids.end(), f.ssid) == ssids.end()) ssids.push_back(f.ssid);
  int idx = 0, restored = 0;
  for (const auto& s : ssids) {
    int passwords = 0, seen = 0;
    const Found* one = nullptr;
    for (const auto& f : found)
      if (f.ssid == s) {
        ++passwords;
        seen += f.copies;
        one = &f;
      }
    const bool saved = WIFI_STORE.hasSavedCredential(s);
    const char* what = saved            ? "saved already, left"
                       : passwords != 1 ? "several passwords, left"
                       : !a.restore     ? "one password (run with restore)"
                       : WIFI_STORE.addCredential(s, one->pw) ? (++restored, "restored")
                                                              : "restore FAILED";
    rt_kprintf("BOBO_ID wifi-rescue: network %d ssid_len=%u ssid_hash=%04lx passwords=%d copies=%d -> %s\n", ++idx,
               static_cast<unsigned>(s.size()),
               static_cast<unsigned long>(fnv32(reinterpret_cast<const uint8_t*>(s.data()), s.size()) & 0xffff),
               passwords, seen, what);
  }
  for (auto& f : found) wipe(f.pw);
  rt_kprintf("BOBO_ID wifi-rescue: done, %d network(s) restored\n", restored);
}

// `bobo_id wifi-guard-test drop|legacy` (v1211 test of guardWifi on the board, no old image needed): makes wifi.json
// look as an image without this file leaves it - drop: every credential removed, the last-connected network kept (what
// WifiCredentialStore's re-save after a checksum mismatch writes); legacy: every credential put into the old fixed key
// (a password typed in on such an image) - then runs the start-up guard and reloads WIFI_STORE. `drop` needs the keep
// copy (bobo_id: keep=yes).
void guardTest(bool legacy) {
  const char* path = sdpaths::kWifiFile;
  std::string text;
  JsonDocument doc;
  const bool have = bobo::storage::readFileToString(kTag, path, 16 * 1024, text) && !deserializeJson(doc, text);
  wipe(text);
  if (!have) {
    rt_kprintf("BOBO_ID guard-test: no wifi.json\n");
    return;
  }
  std::string keepNow;
  const bool haveKeepNow = readKeep(keepNow);
  wipe(keepNow);
  if (!legacy && !haveKeepNow) {
    rt_kprintf("BOBO_ID guard-test: no keep copy, nothing dropped\n");
    return;
  }
  int n = 0;
  if (legacy) {
    for (JsonObject o : doc["credentials"].as<JsonArray>()) {
      const uint32_t want = o["password_crc32"] | 0u;
      std::string out;
      if (o["password_obf"].is<const char*>() &&
          rekey(o["password_obf"].as<const char*>(), out, g_mac, kLegacy,
                [&](const std::string& p) { return crc32(p) == want; })) {
        o["password_obf"].set(out);
        ++n;
      }
      wipe(out);
    }
  } else {
    n = static_cast<int>(doc["credentials"].size());
    doc["credentials"].to<JsonArray>();
  }
  std::string out;
  serializeJson(doc, out);
  const bool ok = writeAtomically(path, out);
  wipe(out);
  rt_kprintf("BOBO_ID guard-test: %s %d credential(s) (%s); running the start-up guard\n",
             legacy ? "put into the old key" : "dropped", n, ok ? "written" : "NOT written");
  guardWifi();
  WIFI_STORE.loadFromFile();
  rt_kprintf("BOBO_ID guard-test: WIFI_STORE has %u network(s) now\n",
             static_cast<unsigned>(WIFI_STORE.getCredentialCount()));
}

}  // namespace

// app/net/https_sifli.cpp: BoBo Cloud's device API only with a per-chip identity - a start that fell back to the old
// fixed address (UID unreadable, migration incomplete) must not check in as the one ID every old SiFli board shared.
bool bobo_sifli_identity_per_chip() {
  ensureMac();
  return g_fromUid;
}

// shim/m6/esp_mac.h
esp_err_t bobo_sifli_read_mac(uint8_t* mac, esp_mac_type_t type) {
  ensureMac();
  memcpy(mac, g_mac, 6);
  if (type == ESP_MAC_WIFI_SOFTAP) mac[5] = static_cast<uint8_t>(mac[5] + 1);
  if (type == ESP_MAC_BT) mac[5] = static_cast<uint8_t>(mac[5] + 2);
  if (type == ESP_MAC_ETH) mac[5] = static_cast<uint8_t>(mac[5] + 3);
  return ESP_OK;
}

namespace bobo::app_sifli {

void migrateIdentity() {
  ensureMac();
  const uint32_t t0 = rt_tick_get();
  if (!g_fromUid) {
    LOG_ERR(kTag, "chip UID unreadable: the legacy fixed address stays (no migration)");
    return;
  }
  const std::string id = idString(g_mac);
  std::string marker;
  if (bobo::storage::exists(kMarker) && bobo::storage::readFileToString(kTag, kMarker, 512, marker)) {
    JsonDocument m;
    if (!deserializeJson(m, marker)) {
      const char* was = m["id"] | "";
      if (id == was) {  // this card is in this chip's key already
        g_cardOurs = true;
        guardWifi();
        cloudTokenGuard();
        return;
      }
      LOG_ERR(kTag, "this card's values are keyed for another SiFli board (id %s, this board %s): left as they are",
              was, id.c_str());
      return;
    }
  }
  // Evidence that this card was written by an old SiFli image (see g_rekeyUnverified).
  int evidence = 0;
  {
    std::string text;
    JsonDocument doc;
    if (bobo::storage::exists(sdpaths::kWifiFile) &&
        bobo::storage::readFileToString(kTag, sdpaths::kWifiFile, 16 * 1024, text) && !deserializeJson(doc, text))
      for (JsonObjectConst o : doc["credentials"].as<JsonArrayConst>())
        if (credOk(o, kLegacy)) ++evidence;
    wipe(text);
    for (const char* f : {BOBO_SD_WEREAD_DIR "/session.bin", BOBO_SD_WEREAD_DIR "/native-session.bin"}) {
      std::string enc, plain;
      if (bobo::storage::exists(f) && bobo::storage::readFileToString(kTag, f, 64 * 1024, enc) &&
          b64decode(enc.c_str(), plain)) {
        xorKey(plain, kLegacy);
        if (plain.size() >= 5 && !plain.compare(0, 5, "WRA1\n")) ++evidence;
      }
      wipe(enc);
      wipe(plain);
    }
  }
  g_rekeyUnverified = evidence > 0;
  if (!g_rekeyUnverified)
    LOG_INF(kTag, "no value on this card checks out under the old SiFli key: unverifiable values left as they are");
  Counts c;
  forEachEntry(BOBO_SD_DATA_DIR, false, [&](const std::string& p) {
    const size_t n = p.size();
    if (n > 5 && !p.compare(n - 5, 5, ".json") && p != kMarker) migrateJson(p.c_str(), false, kLegacy, g_mac, c);
  });
  forEachEntry(sdpaths::kAppsDir, true,
               [&](const std::string& dir) { migrateJson((dir + "/state.json").c_str(), true, kLegacy, g_mac, c); });
  migrateWholeFile(BOBO_SD_WEREAD_DIR "/session.bin", "WRA1\n", kLegacy, g_mac, c);
  migrateWholeFile(BOBO_SD_WEREAD_DIR "/native-session.bin", "WRA1\n", kLegacy, g_mac, c);
  if (c.failed) {
    // Some values are still in the old key: this start keeps reporting the old address, so no store reads them
    // with the new key (wifi.json would drop a password whose checksum does not match). Retried next start.
    LOG_ERR(kTag, "identity migration incomplete (%d file(s) failed): the old address this start, retried next",
            c.failed);
    memcpy(g_mac, kLegacy, 6);
    g_fromUid = false;
    return;
  }
  JsonDocument m;
  m["v"] = 1;
  m["id"] = id;
  std::string out;
  serializeJson(m, out);
  const bool ok = writeAtomically(kMarker, out);
  rt_kprintf("BOBO_ID migrated: %d value(s) in %d file(s), %d left as they were, marker %s, %lu ms\n", c.values,
             c.files, c.skipped, ok ? "written" : "NOT written", static_cast<unsigned long>(rt_tick_get() - t0));
  if (ok) {
    g_cardOurs = true;
    guardWifi();  // starts (or puts back from) the keep copy
    cloudTokenGuard();
  }
}

}  // namespace bobo::app_sifli

// Console: which identity this board reports (the address is printed with its middle bytes masked);
// `bobo_id wifi-rescue [restore] [clusters]` (see wifiRescue; its own 12 KiB thread: SD + JSON + a wifi.json save).
static void bobo_id(int argc, char** argv) {
  ensureMac();
  const bool rescue = argc >= 2 && !strcmp(argv[1], "wifi-rescue");
  const bool test = argc >= 3 && !strcmp(argv[1], "wifi-guard-test") && (!strcmp(argv[2], "drop") || !strcmp(argv[2], "legacy"));
  if (rescue || test) {
    if (!g_fromUid) {
      rt_kprintf("BOBO_ID %s: no per-chip identity on this start\n", argv[1]);
      return;
    }
    static RescueArgs args;
    args = {false, 20000, test ? (!strcmp(argv[2], "drop") ? 1 : 2) : 0};
    for (int i = 2; rescue && i < argc; ++i) {
      if (!strcmp(argv[i], "restore"))
        args.restore = true;
      else if (atol(argv[i]) > 0)
        args.span = static_cast<uint32_t>(atol(argv[i]));
    }
    rt_thread_t t = rt_thread_create(
        "id_rescue",
        [](void* p) {
          const auto& a = *static_cast<RescueArgs*>(p);
          if (a.guardTest)
            guardTest(a.guardTest == 2);
          else
            wifiRescue(a);
        },
        &args, 12 * 1024, 20, 10);
    if (t)
      rt_thread_startup(t);
    else
      rt_kprintf("BOBO_ID wifi-rescue: no thread\n");
    return;
  }
  std::string keepNow;
  const bool haveKeepNow = readKeep(keepNow);
  int keptNets = 0;
  if (haveKeepNow) {
    JsonDocument kd;
    if (!deserializeJson(kd, keepNow)) keptNets = static_cast<int>(kd["credentials"].size());
  }
  wipe(keepNow);
  rt_kprintf("BOBO_ID source=%s mac=%02x:%02x:**:**:**:%02x id=%s marker=%s card=%s keep=%d network(s) (internal flash)%s\n",
             g_fromUid ? "efuse-uid" : "legacy-fixed", g_mac[0], g_mac[1], g_mac[5], idString(g_mac).c_str(),
             bobo::storage::exists(kMarker) ? "yes" : "no", g_cardOurs ? "ours" : "not-ours", keptNets,
             bobo::storage::exists(kWifiKeep) ? ", old card keep file present" : "");
}
MSH_CMD_EXPORT(bobo_id, SiFli identity: source / masked address; wifi-rescue [restore] [clusters]; wifi-guard-test drop|legacy);
