// Talks to a made-up crew from the command line, with the mod's own code (src/talk), so voices and
// answers can be tried without the game. Orders are only printed.
//
//   talk_test.exe "Mary, follow me" ["..." more lines]   typed
//   talk_test.exe mic <seconds>                          records, then sends what was said
//   talk_test.exe hear "Mary, fetch fiber" ["..."]       a voice says it; what's understood, without and with word hints
//   talk_test.exe quiet <seconds>                        says nothing: the crew may speak up (with AF_TALK_SOON=1, soon)
//   talk_test.exe --model 1 ...                         another Claude: the index in talk::kModels
//   talk_test.exe --at http://127.0.0.1:8123 ...         against a stand-in (mock_services.py) instead
//   talk_test.exe --voices-at http://127.0.0.1:8123 ...  real answers, only the voices from the stand-in
//
// Uses the keys in %LOCALAPPDATA%\atlas-fixes\keys.txt and costs what the services charge.

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/secrets.h"
#include "talk/audio.h"
#include "talk/services.h"
#include "talk/talk.h"

using namespace af;

namespace {

talk::Scene MakeScene() {
    talk::Scene s;
    s.ready = true;
    s.where = "aboard the Ramshackle Sloop \"Grey Gull\", with 1 manned sail";
    s.captain = "Captain's health 80%, food 15%, water 10%. The captain is freezing, parched, very low on vitamin C, soaked.";
    s.facing = 2;
    s.bag = "40 Wood, 12 Raw Meat, 20 Thatch, 8 Flint";
    s.containers = "4: Campfire, 3 m away, not lit (burns Wood, Thatch), empty\n";
    s.stations = "7: Handling Sail, toward the bow, port, 4 m away, unmanned\n";
    s.concerns = {{"captain:vitaminC", "the captain is very low on vitamin C"}, {"2:pay", "Bawdy Joe Nine Fingers hasn't been paid"}};
    s.crew = {{1, "Feared Mary the Wanderer", true, 14, "following the captain", "defends", 3, "wears and holds: Cloth Shirt, Spear; carries: 2 Bandage"},
              {2, "Bawdy Joe Nine Fingers", false, 9, "at the Handling Sail", "peaceful", 8, "carries: 1 Stone Pick, 3 Stone"}};
    return s;
}

int Hear(const std::vector<std::string>& lines) {
    const talk::Endpoints at;
    std::vector<talk::Voice> voices;
    std::string error;
    if (!talk::ListVoices(at, voices, error) || voices.empty()) return printf("PROBLEM %s\n", error.c_str()), 1;
    std::vector<std::string> names;
    for (const talk::Sailor& s : MakeScene().crew) names.push_back(s.name);
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string pcm;
        if (!talk::TextToSpeech(at, voices[i % voices.size()].id, lines[i], [&](std::string_view p) { pcm += p; }, error, [] { return false; }))
            return printf("PROBLEM %s\n", error.c_str()), 1;
        const auto* in = reinterpret_cast<const int16_t*>(pcm.data());
        std::vector<int16_t> mic;  // 24 to 16 kHz, quiet, with some hiss: a poor microphone
        for (size_t k = 0; k + 2 < pcm.size() / 2; k += 3)
            for (const int v : {in[k] + 0, (in[k + 1] + in[k + 2]) / 2}) mic.push_back(int16_t(v / 20 + std::rand() % 41 - 20));
        talk::Louder(mic);
        printf("said:    %s\n", lines[i].c_str());
        for (const bool hints : {false, true}) {
            config::SetBool("talk:hints", hints);
            std::string text;
            if (!talk::SpeechToText(at, mic, names, text, error)) return printf("PROBLEM %s\n", error.c_str()), 1;
            printf("%s %s\n", hints ? "hints:  " : "without:", text.c_str());
        }
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.size() >= 2 && args[0] == "--model") config::SetFloat("talk:model", float(std::atof(args[1].c_str()))), args.erase(args.begin(), args.begin() + 2);
    std::string at, voicesAt;
    if (args.size() >= 2 && (args[0] == "--at" || args[0] == "--voices-at"))
        (args[0] == "--at" ? at : voicesAt) = args[1], args.erase(args.begin(), args.begin() + 2);
    if (args.empty()) return printf("what should be said?\n"), 2;
    if (const std::string missing = talk::Missing(); !missing.empty())
        return printf("%s Put it into %s\n", missing.c_str(), secrets::FileName().c_str()), 2;

    if (args[0] == "hear") return Hear({args.begin() + 1, args.end()});

    talk::SetScene(MakeScene());
    talk::SetPlaces({{1, {-0.8f, 0.6f, 3}}, {2, {0.9f, 0.4f, 8}}});
    talk::Start(
        [](const talk::Order& order) {
            std::string who;
            for (int id : order.who) who += " " + std::to_string(id);
            printf("  ORDER %s%s\n", order.what.c_str(), who.c_str());
            for (const auto& m : order.put) printf("    put %d %s\n", m.amount, m.item.c_str());
            if (!order.gather.empty()) printf("    gather %s, %d, make %d, for self %d\n", order.gather.c_str(), order.amount, order.thenMake, order.forSelf);
            if (order.container) printf("    at %d, fire '%s'\n", order.container, order.fire.c_str());
            if (order.what == "attack_target") return talk::Outcome{false, "There's nothing to attack in the captain's sight."};
            return talk::Outcome{true, "Done."};
        },
        at, voicesAt.empty() ? at : voicesAt);

    if (args[0] == "quiet") {
        const int seconds = args.size() > 1 ? std::atoi(args[1].c_str()) : 10;
        double shown = 0;
        for (const double begun = talk::Now(); talk::Now() - begun < seconds;) {
            Sleep(50);
            for (const talk::Line& l : talk::Look().lines)
                if (l.at > shown) printf("%5.1f s  %s: %s\n", l.at - begun, l.speaker.c_str(), l.text.c_str()), shown = l.at;
        }
        fflush(stdout);
        ExitProcess(0);
    }
    if (args[0] == "mic") {
        const int seconds = args.size() > 1 ? std::atoi(args[1].c_str()) : 4;
        printf("speak now (%d s)\n", seconds);
        talk::StartListening();
        Sleep(DWORD(seconds) * 1000);
        talk::StopListening(true);
        args = {""};
    }
    bool problem = false;
    double shown = 0;
    for (const std::string& line : args) {
        if (!line.empty()) talk::Say(line);
        const double begun = talk::Now();
        bool busy = false;
        for (;;) {
            Sleep(20);
            const talk::View v = talk::Look();
            for (const talk::Line& l : v.lines)
                if (l.at > shown) {
                    printf("%5.1f s  %s: %s\n", l.at - begun, l.speaker.empty() ? "Captain" : l.speaker.c_str(), l.text.c_str());
                    shown = l.at;
                }
            if (!v.problem.empty() && v.problemAt > begun) problem = true, printf("PROBLEM %s\n", v.problem.c_str());
            busy |= v.phase != talk::Phase::Idle;
            if ((busy && v.phase == talk::Phase::Idle) || problem || talk::Now() - begun > 90) break;
        }
        if (!busy || problem) break;
    }
    const talk::View v = talk::Look();
    printf("Claude $%.4f, %lld characters spoken, %.1f s listened\n", v.dollars, v.spoken, v.listened);
    fflush(stdout);
    ExitProcess(problem ? 1 : 0);  // the talk thread never ends by itself
}
