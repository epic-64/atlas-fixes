#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

// The two services the crew talks through: Claude (what they say and do) and ElevenLabs (the
// player's speech to text, and the crew's voices). Blocking: only for the talk thread.
namespace af::talk {

using Json = nlohmann::ordered_json;  // keeps the order of keys, so a conversation is sent back as it came

struct Endpoints {  // other addresses only for tests
    std::string claude = "https://api.anthropic.com";
    std::string voices = "https://api.elevenlabs.io";
};

// What has been used since the game started.
struct Usage {
    int64_t spoken = 0;    // characters turned into speech
    double listened = 0;   // seconds turned into text
    double dollars = 0;    // what Claude charged
};

struct Voice {
    std::string id, name;
    bool female = false, male = false;
    int salt = 0;  // how well it would suit an old sailor, by ElevenLabs' own description of it
};

using Cancelled = std::function<bool()>;

// Each returns false and says why in `error` (readable for the player, without any key).
// The language the captain speaks ("talk:language", an index into kLanguages; 0 = recognise it):
// fixed, an accent isn't taken for another language, and the crew answer in it.
struct Language {
    const char *name, *code;  // code: ISO 639-1, "" to recognise it
};
inline constexpr Language kLanguages[] = {
    {"Recognise it", ""}, {"English", "en"}, {"German", "de"},     {"French", "fr"},   {"Spanish", "es"},
    {"Italian", "it"},    {"Portuguese", "pt"}, {"Dutch", "nl"},   {"Polish", "pl"},   {"Russian", "ru"},
    {"Turkish", "tr"},    {"Swedish", "sv"},  {"Japanese", "ja"},  {"Korean", "ko"},   {"Chinese", "zh"},
};
const Language& SpokenLanguage();

// Which Claude answers ("talk:model", an index into kModels). Dollars per million tokens; the
// cache is written for 5 minutes or an hour.
struct Model {
    const char* id;
    double input, cacheWrite, cacheWriteHour, cacheRead, output;
    bool fallback;  // an answer declined by mistake can go to another model
};
inline constexpr Model kModels[] = {
    {"claude-opus-5-5", 4, 5, 8, 0.2, 20, true},
    {"claude-sonnet-5-5", 2, 2.5, 4, 0.1, 10, true},
    {"claude-haiku-5-5", 0.1, 0.125, 0.2, 0.01, 0.5, false},
};
const Model& ChosenModel();

// `names`: words it's likely to hear (who's around, what they carry), so it doesn't write something
// that only sounds like them. Those first in the list matter most: at most 100 are sent.
bool SpeechToText(const Endpoints& at, const std::vector<int16_t>& samples, const std::vector<std::string>& names, std::string& text,
                  std::string& error);
bool ListVoices(const Endpoints& at, std::vector<Voice>& voices, std::string& error);
// `onAudio` gets 16 bit mono samples at kVoiceRate as they arrive.
bool TextToSpeech(const Endpoints& at, const std::string& voice, const std::string& text,
                  const std::function<void(std::string_view)>& onAudio, std::string& error, const Cancelled& cancelled);
// One Messages API call. `answer` is the whole response.
bool AskClaude(const Endpoints& at, const std::string& system, const Json& tools, const Json& messages, Json& answer,
               std::string& error, Usage& usage);

}  // namespace af::talk
