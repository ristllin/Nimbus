#pragma once
#include <Arduino.h>

// audio_tts - text-to-speech via a provider (OpenAI, Mistral's voxtral-mini-tts, or
// either of them over Cumulo; the models are the ability table's, ability_route.h). Streams the audio response straight to a LittleFS file
// so a multi-KB clip never sits in internal heap (TLS on PSRAM). Two consumers:
//   - the on-device speaker readout: "wav" -> solide::audio::playWavFile; "mp3" ->
//     music::streamMp3File (vendored minimp3). The wire decides the format (see
//     core::speakerTtsFormat): Mistral, and OpenAI with an own key (its chat address,
//     lane E2-VOX651), make MP3 only.
//   - Telegram voice replies ("mp3" -> telegram::sendMedia(audio)).
// Fail-open: returns 0 on any failure (the caller falls back to text and says why).
namespace agent {
namespace tts {

bool available();   // an OpenAI key is configured

// The provider that will actually voice a request ("openai" | "mistral"): the
// configured provider, or the other one when the configured has no key but the
// other does (so the device still speaks). speakOnDevice picks the playback format
// from this so the format always matches the synthesizing provider.
String activeProvider();

// Why no clip was made. `account` (E2-SML2): it is the provider's refusal, its closed gate or its missing key, never the
// network's or the device's.
struct SpeechFail {
  String why;
  bool   account = false;
  // No key and no row of the table has a voice left, a voice nobody was told of yet, or one that did not read the text:
  // the words go out as text. False for engine 1.
  bool   nothingSpeaks = false;
};

// Synthesize `text` to `outPath` on LittleFS. `format` ("mp3" | "wav") is honored
// only by OpenAI; Mistral (Voxtral) always returns MP3, so a "wav" request on a
// Mistral device returns 0 rather than writing MP3 into a .wav. `voice` nullptr
// picks the provider default (Mistral en_paul_neutral / OpenAI alloy). Returns
// audio bytes written (0 = fail). The on-device speaker plays WAV directly and MP3
// through the vendored minimp3 decoder, so both formats reach the speaker.
// The read window is sized to the text (nimbus::orch::ttsDeadlineMs). A clip the
// window or a dropped connection cut short is never used: the partial file is
// removed and 0 returned, with "truncated at N B" in `fail` (when given), as every
// other failure names its reason there.
size_t synthesizeToFile(const String& text, const char* outPath,
                        const char* format = "mp3", const char* voice = nullptr,
                        SpeechFail* fail = nullptr);

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// The same for the device's speaker: each row of the table is asked in the format its wire makes, WAV from OpenAI's
// speech address and MP3 from the others. `mp3`: the clip is /reply.mp3, else /reply.wav (what sfx::speakReply plays).
size_t synthesizeForSpeaker(const String& text, bool& mp3, SpeechFail* fail);
#endif

}  // namespace tts
}  // namespace agent
