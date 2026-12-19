#include "talk/services.h"

#include <cctype>
#include <cstring>
#include <format>
#include <set>

#include "core/config.h"
#include "core/http.h"
#include "core/log.h"
#include "core/secrets.h"
#include "talk/audio.h"

namespace af::talk {
namespace {

constexpr char kClaudeModel[] = "claude-opus-5-5";
constexpr char kListenModel[] = "scribe_v3";
constexpr char kVoiceModel[] = "eleven_v4_turbo";  // made for live conversation, takes cues such as [laughs]

// What went wrong, for the player and the log. The services put their reason in the body.
std::string Reason(const char* who, const http::Response& r) {
    if (!r.status) return std::format("{}: {}", who, r.error);
    std::string detail;
    const Json body = Json::parse(r.body, nullptr, false);
    if (body.is_object()) {
        // Anthropic: {"error": {"message"}}. ElevenLabs: {"detail": {"message"}}, or a list of {"msg"}.
        for (const char* key : {"error", "detail"}) {
            const auto it = body.find(key);
            if (it == body.end()) continue;
            if (it->is_string()) detail = it->get<std::string>();
            if (it->is_object()) detail = it->value("message", "");
            if (it->is_array() && !it->empty() && it->front().is_object()) detail = it->front().value("msg", "");
        }
    }
    const char* plain = r.status == 401   ? "the key isn't accepted"
                        : r.status == 429 ? "too many requests, or the plan is used up"
                        : r.status >= 500 ? "the service is busy"
                        : r.status >= 400 ? "the request was refused"
                                          : r.error.c_str();
    return std::format("{}: {} ({}{}{})", who, plain, r.status, detail.empty() ? "" : ": ", detail.substr(0, 200));
}

std::pair<std::string, std::string> VoiceKey() { return {"xi-api-key", secrets::Get("ELEVENLABS_API_KEY")}; }

// Premade voices are mostly polished narrators: prefer the rough, older, non-American ones.
int Salt(const Json& labels, std::string description) {
    auto label = [&](const char* key) { return labels.value(key, std::string()); };
    for (char& c : description) c = char(std::tolower(static_cast<unsigned char>(c)));
    int salt = 0;
    const std::string accent = label("accent"), age = label("age"), kind = label("descriptive"), use = label("use_case");
    if (accent == "irish" || accent == "scottish") salt += 3;
    if (accent == "british" || accent == "australian") salt += 2;
    if (age == "old") salt += 2;
    if (age == "middle_aged") salt += 1;
    for (const char* rough : {"rough", "gruff", "raspy", "gravel", "husky", "deep", "mature", "weathered", "pirate", "sailor"})
        if (kind.find(rough) != std::string::npos || description.find(rough) != std::string::npos) salt += 2;
    if (use == "characters_animation" || use == "narrative_story") salt += 1;
    for (const char* smooth : {"social_media", "informative_educational", "advertisement"})
        if (use == smooth) salt -= 2;
    for (const char* smooth : {"cute", "sassy", "hyped", "professional", "upbeat", "chill", "classy", "bright"})
        if (kind == smooth) salt -= 2;
    return salt;
}

std::string Dump(const Json& json) { return json.dump(-1, ' ', false, Json::error_handler_t::replace); }

}  // namespace

double Usage::ClaudeDollars() const {  // Claude Opus 5.5, per million tokens
    return (double(input) * 4 + double(cacheWrite) * 5 + double(cacheWriteHour) * 8 + double(cacheRead) * 0.2 + double(output) * 20) / 1e6;
}

const Language& SpokenLanguage() {
    const int i = int(config::GetFloat("talk:language", 0) + 0.5f);
    return kLanguages[i >= 0 && i < int(std::size(kLanguages)) ? i : 0];
}

namespace {

// What captains say that everyday speech doesn't have.
constexpr const char* kSeaWords[] = {
    "Captain", "crew", "ashore", "aboard", "anchor", "furl the sails", "open the sails", "Handling Sail", "Speed Sail", "Weight Sail",
    "schooner", "brigantine", "galleon", "sloop", "ramshackle sloop", "shipyard", "cannon", "ballista", "grappling hook", "campfire",
    "forge", "smithy", "loom", "tannery", "thatch", "fiber", "flint", "hide", "keratin", "metal ingot", "stone pick", "hatchet",
    "bandage", "treasure map", "spyglass", "follow me", "stay here", "everyone to me", "come to me", "man the sails", "attack that",
};

// 100 at most: with more, every request is billed as 20 seconds.
std::vector<std::string> KeyTerms(const std::vector<std::string>& names) {
    std::vector<std::string> out;
    std::set<std::string> had;
    auto add = [&](const std::string& raw) {
        std::string t;
        for (const char c : raw) t += std::strchr("<>{}[]\\\r\n\t", c) && c ? ' ' : c;
        int words = 0;
        for (size_t i = 0; i < t.size(); ++i) words += t[i] != ' ' && (i == 0 || t[i - 1] == ' ');
        std::string key = t;
        for (char& c : key) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (words < 1 || words > 5 || t.size() >= 50 || out.size() >= 100 || !had.insert(key).second) return;
        out.push_back(std::move(t));
    };
    const size_t own = 100 - std::size(kSeaWords);
    for (size_t i = 0; i < names.size() && out.size() < own; ++i) add(names[i]);
    for (const char* w : kSeaWords) add(w);
    return out;
}

}  // namespace

bool SpeechToText(const Endpoints& at, const std::vector<int16_t>& samples, const std::vector<std::string>& names, std::string& text,
                  std::string& error) {
    const std::string mark = "----atlas-fixes-7c1f2a90b3";
    http::Request q;
    q.url = at.voices + "/v1/speech-to-text";
    q.headers = {VoiceKey(), {"Content-Type", "multipart/form-data; boundary=" + mark}};
    auto field = [&](const char* name, const char* value) {
        q.body += std::format("--{}\r\nContent-Disposition: form-data; name=\"{}\"\r\n\r\n{}\r\n", mark, name, value);
    };
    field("model_id", kListenModel);
    field("file_format", "pcm_s16le_16");
    field("tag_audio_events", "false");
    field("no_verbatim", "true");
    if (const Language& spoken = SpokenLanguage(); *spoken.code) field("language_code", spoken.code);
    if (config::GetBool("talk:hints", true))
        for (const std::string& term : KeyTerms(names)) field("keyterms", term.c_str());
    q.body += std::format("--{}\r\nContent-Disposition: form-data; name=\"file\"; filename=\"speech.pcm\"\r\n"
                          "Content-Type: application/octet-stream\r\n\r\n",
                          mark);
    q.body.append(reinterpret_cast<const char*>(samples.data()), samples.size() * sizeof(int16_t));
    q.body += std::format("\r\n--{}--\r\n", mark);

    const http::Response r = http::Send(q);
    if (!r.Ok()) return error = Reason("ElevenLabs", r), false;
    const Json body = Json::parse(r.body, nullptr, false);
    if (!body.is_object() || !body.contains("text") || !body["text"].is_string())
        return error = "ElevenLabs: an answer without text", false;
    text = body["text"].get<std::string>();
    return true;
}

bool ListVoices(const Endpoints& at, std::vector<Voice>& voices, std::string& error) {
    http::Request q;
    q.method = "GET";
    q.url = at.voices + "/v2/voices?page_size=100";
    q.headers = {VoiceKey()};
    const http::Response r = http::Send(q);
    if (!r.Ok()) return error = Reason("ElevenLabs", r), false;
    const Json body = Json::parse(r.body, nullptr, false);
    if (!body.is_object() || !body.contains("voices") || !body["voices"].is_array())
        return error = "ElevenLabs: no list of voices", false;
    for (const Json& v : body["voices"]) {
        if (!v.is_object() || !v.contains("voice_id") || !v["voice_id"].is_string()) continue;
        // ElevenLabs' own, and those the player added from the library. Not clones nor ones made
        // for something else.
        const std::string category = v.value("category", "");
        if (category != "premade" && category != "professional") continue;
        Voice voice;
        voice.id = v["voice_id"].get<std::string>();
        voice.name = v.value("name", "");
        if (const auto labels = v.find("labels"); labels != v.end() && labels->is_object()) {
            const std::string gender = labels->value("gender", "");
            voice.female = gender == "female";
            voice.male = gender == "male";
            voice.salt = Salt(*labels, v.value("description", "")) + (category == "professional" ? 2 : 0);
        }
        voices.push_back(std::move(voice));
    }
    if (voices.empty()) return error = "ElevenLabs: this account has no voices", false;
    return true;
}

bool TextToSpeech(const Endpoints& at, const std::string& voice, const std::string& text,
                  const std::function<void(std::string_view)>& onAudio, std::string& error, const Cancelled& cancelled) {
    http::Request q;
    q.url = std::format("{}/v1/text-to-speech/{}/stream?output_format=pcm_{}", at.voices, voice, kVoiceRate);
    q.headers = {VoiceKey(), {"Content-Type", "application/json"}};
    q.body = Dump(Json{{"text", text}, {"model_id", kVoiceModel}});
    const http::Response r = http::Send(q, onAudio, cancelled);
    if (r.Ok() || r.error == "cancelled") return true;
    return error = Reason("ElevenLabs", r), false;
}

bool AskClaude(const Endpoints& at, const std::string& system, const Json& tools, const Json& messages, Json& answer,
               std::string& error, Usage& usage) {
    http::Request q;
    q.url = at.claude + "/v1/messages";
    q.headers = {{"x-api-key", secrets::Get("ANTHROPIC_API_KEY")},
                 {"anthropic-version", "2026-10-21"},
                 {"anthropic-beta", "server-side-fallback-2026-07-01"},
                 {"Content-Type", "application/json"}};
    q.body = Dump(Json{
        {"model", kClaudeModel},
        {"max_tokens", 4000},                    // room for thinking; the lines themselves are short
        {"output_config", {{"effort", "low"}}},  // somebody is waiting for an answer
        {"cache_control", {{"type", "ephemeral"}}},  // the conversation so far, for 5 minutes
        {"fallbacks", "default"},  // pirate talk that's declined by mistake goes to another model
        // The tools and this are the same for every conversation: kept for an hour, on their own.
        {"system", Json::array({Json{{"type", "text"}, {"text", system}, {"cache_control", {{"type", "ephemeral"}, {"ttl", "1h"}}}}})},
        {"tools", tools},
        {"messages", messages},
    });

    http::Response r = http::Send(q);
    if (r.status == 429 || r.status >= 500) {  // once more, when it may just have been a bad moment
        log::Info("talk: Claude answered {}, trying once more", r.status);
        r = http::Send(q);
    }
    if (!r.Ok()) return error = Reason("Claude", r), false;
    answer = Json::parse(r.body, nullptr, false);
    if (!answer.is_object() || !answer.contains("content") || !answer["content"].is_array())
        return error = "Claude: an answer that can't be read", false;
    if (const auto u = answer.find("usage"); u != answer.end() && u->is_object()) {
        auto count = [](const Json& in, const char* key) -> int64_t {
            const auto it = in.find(key);
            return it != in.end() && it->is_number_integer() ? it->get<int64_t>() : 0;
        };
        Usage now;
        now.input = count(*u, "input_tokens");
        now.cacheRead = count(*u, "cache_read_input_tokens");
        now.output = count(*u, "output_tokens");
        if (const auto c = u->find("cache_creation"); c != u->end() && c->is_object()) now.cacheWriteHour = count(*c, "ephemeral_1h_input_tokens");
        now.cacheWrite = count(*u, "cache_creation_input_tokens") - now.cacheWriteHour;
        log::Info("talk: tokens: {} from the cache, {} stored for 5 minutes, {} for an hour, {} neither, {} answered (${:.4f})", now.cacheRead,
                  now.cacheWrite, now.cacheWriteHour, now.input, now.output, now.ClaudeDollars());
        usage.input += now.input;
        usage.cacheWrite += now.cacheWrite;
        usage.cacheWriteHour += now.cacheWriteHour;
        usage.cacheRead += now.cacheRead;
        usage.output += now.output;
    }
    return true;
}

}  // namespace af::talk
