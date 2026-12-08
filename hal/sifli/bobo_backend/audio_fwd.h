// bobo-hal SiFli backend: the handles of <bobo/audio.h> (port/audio-usb 626cb32b interface, the "bobo::audio /
// bobo::usb" contract). In / Out each hold one client of hal/sifli/audio_sifli.h (an SDK audio server client: the
// PDM1 microphone / the AUDCODEC speaker); Pipe is a byte ring whose control block is defined in bobo_backend/audio.h.
// Forward declarations only, so src/ai/VoiceAudio.h stays free of SDK headers.
#pragma once

namespace bobo::audio {

namespace sifli {
class Output;
class Capture;
}  // namespace sifli

struct In {
  sifli::Capture* handle = nullptr;
};
struct Out {
  sifli::Output* handle = nullptr;
};
struct PipeControl;
using Pipe = PipeControl*;

}  // namespace bobo::audio
