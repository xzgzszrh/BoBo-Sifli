// bobo-sifli SF-AUDIO: the SiFli version of BoBo's Bluetooth audio service (src/audio/BluetoothAudio.h, interface
// unchanged; ESP32's BluetoothAudio.cpp drives the Metalio boards' external Bluetooth module over UART and is not
// built here). bobo-sifli does not link the SiFli Bluetooth host yet (BT stack + A2DP source, LCPU patch, ~100+ KB
// SRAM), so this is the board without Bluetooth audio: supported() = false,
// every audio session takes the device speaker and mic (Route::Local), and the link rate on that route is 16 kHz -
// the Metalio module's local mode rate, which BoBo's voice path (VoiceAudio::kSampleRate, Opus, the capsule recorder)
// is built around; media is resampled to it by its player (LocalPlaybackOutput), as on ESP32.
#include <GfxRenderer.h>

#include "ai/VoiceAudio.h"
#include "audio/BluetoothAudio.h"

namespace bt {

bool headsetConnected() { return false; }
const char* headsetName() { return ""; }
bool supported() { return false; }
Mode mode() { return Mode::Local; }
Link link() { return Link::Idle; }
uint32_t revision() { return 0; }
void currentDevice(Device& out) { out = Device{}; }
void connect(const Device&) {}
bool connectLast() { return false; }
void disconnect() {}
void startScan() {}
void stopScan() {}
void enterSpeaker() {}
void exitSpeaker() {}
void playPause() {}
bool scanning() { return false; }
int foundCount() { return 0; }
bool found(int, Device&) { return false; }
int rememberedCount() { return 0; }
bool remembered(int, Device&) { return false; }
void forget(const char*) {}
bool rememberedHas(const char*) { return false; }
bool phoneConnected() { return false; }
const char* speakerName() { return ""; }

void prepareSession(bool) {}
Route startSession(bool) { return Route::Local; }
void endSession() {}
Route sessionRoute(bool) { return Route::Local; }
uint32_t sampleRate(Route) { return voice::VoiceAudio::kSampleRate; }
void sendAt(const char*) {}

bool service(GfxRenderer&) { return false; }
void shutdown() {}
bool serviceRunning() { return false; }
void serialCommand(const char*) {}

}  // namespace bt
