// bobo-sifli SF-M6: explicit SiFli definitions for unported functions that return a class or a C string. A generated
// stub (unported_sifli.cpp) returns 0, which is right for bool / integer / enum / pointer-as-handle results but not
// for a std::string or struct returned by value (the caller's buffer stays uninitialised) nor for a label the caller
// prints. Here they answer what the ESP32 code answers when it is offline / not signed in / the feature is absent.
// Each one goes away when its module compiles on SiFli (network, Bluetooth, store, KOReader sync: step 8).
#include <cstdint>
#include <string>

#include "apps/AppImport.h"
#include "apps/AppStore.h"
#include "audio/BluetoothAudio.h"
#include "ai/VoiceAssistant.h"
#include "fonts/FontDownloadJob.h"
#include "network/BoBoCloud.h"
#include <KOReaderCredentialStore.h>

// bobocloud::status/accountUrl/accountKey/hardwareId/firmwareVersion/firmwareBuild: src/network/BoBoCloud.cpp compiles
// on SiFli since SF-INT (11-22).

// apps::iconCachePath/sizeText/categorySlug/categoryLabel/mineStatusLabel/StoreApp::label: src/apps/AppStore.cpp
// compiles on SiFli since SF-INT v1213 (11-22).

// apps::import::Package::label(): src/apps/AppImport.cpp is compiled since SF-GAPS (传输's app-package page).

// bt::headsetName / speakerName: app/bt_sifli.cpp (SF-AUDIO, the SiFli Bluetooth audio service) defines all of bt::.

// voice::phaseLabel: src/ai/VoiceAssistant.cpp compiles on SiFli since SF-INT (11-22).

// FontDownloadJob::failureText, KOReaderCredentialStore::getBaseUrl/getDeviceName/account: src/fonts/FontDownloadJob.cpp
// and lib/KOReaderSync/KOReaderCredentialStore.cpp are compiled since SF-GAPS (app/gaps/gaps_sifli.scons).
