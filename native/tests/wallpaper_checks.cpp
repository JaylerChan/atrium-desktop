#include "../core/wallpaper/controller.h"
#include "../wallpaper/music.h"
#include "../wallpaper/policy.h"
#include "../wallpaper/project.h"
#include "../wallpaper/spectrum.h"
#include <shellapi.h>
#include <iostream>
#include <algorithm>
#include <cmath>
#include <numbers>
using namespace atrium::wallpaper;
#define CHECK(test)                                                                                                                                            \
    do {                                                                                                                                                       \
        if (!(test)) {                                                                                                                                         \
            std::cerr << "Failed: " #test << " line " << __LINE__ << '\n';                                                                                     \
            return 1;                                                                                                                                          \
        }                                                                                                                                                      \
    } while (false)
int main()
{
    winrt::init_apartment();
    const RECT area{-100, 0, 0, 100};
    CHECK(CoveredPercent(area, {}) == 0);
    CHECK(CoveredPercent(area, {{-140, 0, -60, 100}, {-90, 0, -40, 100}}) == 60);
    CHECK(CoveredPercent(area, {{-100, 0, -50, 100}, {-50, 0, 0, 100}}) == 100);
    CHECK(CoveredPercent(area, {{-100, 0, -50, 100}, {-50, 0, 0, 50}}) == 75);
    Policy p;
    CHECK(p.Update(0, true, false, 0).fps == 30);
    CHECK(p.Update(30, true, false, 30).fps == 20);
    CHECK(!p.Update(60, true, false, 40).suspended);
    CHECK(p.Update(60, true, false, 745).suspended);
    CHECK(p.Update(85, true, false, 800).suspended);
    CHECK(p.Update(100, true, false, 810).suspended);
    CHECK(p.Update(59, true, false, 820).suspended);
    CHECK(!p.Update(59, true, false, 1070).suspended);
    CHECK(p.Update(0, false, false, 1100).mode == Mode::Eco);
    CHECK(p.Update(0, false, true, 1200).suspended);
    CHECK(p.Update(100, true, false, 1300).suspended);
    CHECK(!p.Update(0, true, false, 1310).suspended);
    // Enter and leave manual pause with and without a still-covered desktop.
    CHECK(p.Update(0, true, true, 1500).suspended);
    CHECK(p.Update(65, true, false, 1600).suspended);
    CHECK(p.Update(65, false, true, 1700).suspended);
    CHECK(p.Update(40, false, false, 1800).fps == 8);
    CHECK(p.Update(0, false, false, 1900).fps == 12);
    CHECK(p.Update(0, true, false, 2000).mode == Mode::Immersive);
    ReleaseDelay release;
    CHECK(!release.Elapsed(false, 0));
    CHECK(!release.Elapsed(true, 100));
    CHECK(!release.Elapsed(true, 100 + ReleaseDelay::kDelayMs - 1));
    CHECK(!release.Elapsed(false, 100 + ReleaseDelay::kDelayMs)); // One display is visible again.
    CHECK(!release.Elapsed(true, 100000));
    CHECK(release.Elapsed(true, 100000 + ReleaseDelay::kDelayMs));
    release.Reset();
    CHECK(!release.Elapsed(true, 300000));
    CHECK(!release.Elapsed(false, 400000));
    ClickSequence series;
    for (int i = 0; i < 10; ++i)
        CHECK(series.Next({10, 10}, static_cast<ULONGLONG>(i) * 150, 500, 6, 6) == (i % 2 + 1));
    CHECK(series.Next({10, 10}, 2000, 500, 6, 6) == 1);
    CHECK(series.Next({16, 12}, 2100, 500, 6, 6) == 1);
    CHECK(series.Next({16, 12}, 2701, 500, 6, 6) == 1);
    CHECK(series.Next({17, 11}, 2790, 500, 6, 6) == 2);
    ClickGesture click;
    click.Begin({5, 5});
    click.Move({6, 6}, 4, 4);
    CHECK(click.End(true));
    click.Begin({1, 1});
    click.Move({10, 1}, 4, 4);
    CHECK(!click.End(true));
    click.Begin({1, 1});
    CHECK(!click.End(false));
    Analyzer fft;
    CHECK(fft.Analyze(48000) == Spectrum{});
    for (size_t n = 0; n < Analyzer::kSamples; ++n) {
        const float phase = 2.0f * std::numbers::pi_v<float> * static_cast<float>(n) / Analyzer::kSamples;
        fft.Push(0.5f * std::sin(6 * phase), std::sin(200 * phase));
    }
    const auto bins = fft.Analyze(48000);
    const auto left = std::max_element(bins.begin(), bins.begin() + 64);
    const auto right = std::max_element(bins.begin() + 64, bins.end());
    CHECK(*left > 0.48f && *left < 0.52f && *right > 0.98f);
    CHECK(left - bins.begin() < right - (bins.begin() + 64));
    for (size_t n = 0; n < Analyzer::kSamples; ++n)
        fft.Push(0, 0);
    CHECK(fft.Analyze(48000) == Spectrum{});
    for (size_t i = 0; i < Analyzer::kSamples; ++i)
        fft.Push(0.0f, std::sin(2.0f * std::numbers::pi_v<float> * static_cast<float>(i) / 64.0f));
    const auto oneSide = fft.Analyze(44100);
    CHECK(*std::max_element(oneSide.begin(), oneSide.begin() + 64) < 0.0001f);
    CHECK(*std::max_element(oneSide.begin() + 64, oneSide.end()) > 0.98f);
    auto dir = fs::temp_directory_path() / (L"Atrium-wallpaper-unit-" + std::to_wstring(GetCurrentProcessId()));
    CHECK(fs::create_directory(dir));
    auto source = dir / "project.json";
    auto page = dir / "index.html";
    SaveText(page, L"<html></html>");
    SaveText(source, LR"({"file":"index.html","type":"web","general":{"properties":{"speed":{"type":"slider","min":1,"max":5,"value":1}}}})");
    auto project = LoadProject(source, LR"({"speed":99})");
    CHECK(json::JsonObject::Parse(project.properties).GetNamedObject(L"speed").GetNamedNumber(L"value") == 5);
    CHECK(!ResourcePath(project, L"../index.html"));
    CHECK(!ResourcePath(project, L"\\outside.html"));
    CHECK(!ResourcePath(project, L"file:///C:/x.html"));
    CHECK(!ResourcePath(project, L"%2e%2e/index.html"));
    CHECK(!ResourcePath(LoadProject(page), L"project.json"));
    CHECK(project.origin != LoadProject(page).origin);
    SaveText(source, LR"({"type":"web","general":{"supportsaudioprocessing":true,"properties":{"label":{"type":"textinput","value":"sky"}}}})");
    const auto choice = LoadSelection(MakeSelection(source, LR"({"label":"morning"})", false, true));
    CHECK(!choice.audio && choice.muted);
    CHECK(choice.origin == project.origin);
    CHECK(json::JsonObject::Parse(choice.properties).GetNamedObject(L"label").GetNamedString(L"value") == L"morning");
    CHECK(LoadSelection(MakeSelection(source, L"{}", true, false)).audio);
    SaveText(source, LR"({"type":"scene","file":"index.html"})");
    bool rejected = false;
    try {
        LoadProject(source);
    } catch (...) {
        rejected = true;
    }
    CHECK(rejected);
    std::wstring launchParams, launchErr;
    CHECK(!BuildSettingsLaunchParameters(L"--bogus", L"", L"{}", false, false, L"", launchParams, launchErr));
    CHECK(!BuildSettingsLaunchParameters(L"--apply", L"", L"{}", false, false, L"", launchParams, launchErr));
    const std::wstring badPath = L"C:\\bad\npath.html";
    CHECK(!BuildSettingsLaunchParameters(L"--apply", badPath, L"{}", false, false, L"", launchParams, launchErr));
    const std::wstring sampleSource = LR"(B:\software\Atrium Desktop\Wallpapers\3847834785\project.json)";
    const std::wstring sampleValues = LR"({"label":"a \"quote\"\\tail","speed":2})";
    const std::wstring sampleDataArgs = LR"( --development --data-dir "C:\Temp\Atrium")";
    const bool builtApply = BuildSettingsLaunchParameters(
        L"--apply", sampleSource, sampleValues, true, true, sampleDataArgs, launchParams, launchErr);
    CHECK(builtApply);
    CHECK(launchParams.find(L"--mute --spectrum") != std::wstring::npos);
    int argc = 0;
    const std::wstring fullCmd = L"\"Atrium.Wallpaper.exe\" " + launchParams;
    auto argv = CommandLineToArgvW(fullCmd.c_str(), &argc);
    CHECK(argv != nullptr && argc == 10);
    CHECK(std::wstring_view(argv[1]) == L"--apply");
    CHECK(std::wstring_view(argv[2]) == sampleSource);
    CHECK(std::wstring_view(argv[3]) == L"--values");
    CHECK(std::wstring_view(argv[4]) == sampleValues);
    CHECK(std::wstring_view(argv[5]) == L"--mute");
    CHECK(std::wstring_view(argv[6]) == L"--spectrum");
    CHECK(std::wstring_view(argv[7]) == L"--development");
    CHECK(std::wstring_view(argv[8]) == L"--data-dir");
    CHECK(std::wstring_view(argv[9]) == LR"(C:\Temp\Atrium)");
    LocalFree(argv);
    CHECK(BuildSettingsLaunchParameters(L"--pause", L"", L"", false, false, L"", launchParams, launchErr));
    CHECK(launchParams == L"--pause");

    // Music model, validation, folder scan, playlist resolution and launch params
    CHECK(AudioContentType(L"song.mp3") == L"audio/mpeg");
    CHECK(AudioContentType(L"song.OGG") == L"audio/ogg");
    CHECK(AudioContentType(L"song.flac") == L"audio/flac");
    CHECK(AudioContentType(L"song.wav") == L"audio/wav");
    CHECK(AudioContentType(L"song.m4a") == L"audio/mp4");
    CHECK(AudioContentType(L"song.aac") == L"audio/aac");
    CHECK(AudioContentType(L"song.opus") == L"audio/opus");
    CHECK(AudioContentType(L"malware.exe").empty());
    CHECK(AudioContentType(L"notes.txt").empty());
    CHECK(!ValidateAudioPath(L"\\\\server\\share\\track.mp3"));
    CHECK(!ValidateAudioPath(dir / "missing.ogg"));

    auto musicSub = dir / "music";
    CHECK(fs::create_directory(musicSub));
    auto trackA = musicSub / "alpha.ogg";
    auto trackB = musicSub / "beta.flac";
    auto nonAudio = musicSub / "readme.txt";
    SaveText(trackA, L"fakeoggdata");
    SaveText(trackB, L"fakeflacdata");
    SaveText(nonAudio, L"text");
    CHECK(ValidateAudioPath(trackA).has_value());
    CHECK(!ValidateAudioPath(nonAudio).has_value());

    const auto scanned = ScanAudioFolder(musicSub);
    CHECK(scanned.size() == 2);
    CHECK(scanned[0].title == L"alpha" && scanned[0].format == L"OGG");
    CHECK(scanned[1].title == L"beta" && scanned[1].format == L"FLAC");

    MusicConfig mcfg;
    mcfg.source = MusicSource::Wallpaper;
    mcfg.volume = 0.42;
    mcfg.loopMode = LoopMode::Shuffle;
    mcfg.playWhenCovered = true;
    mcfg.showInIsland = false;
    MusicTrack mt;
    mt.path = trackB;
    mt.title = L"Custom Beta";
    mt.format = L"FLAC";
    mcfg.tracks.push_back(mt);
    mcfg.folders.push_back(musicSub);

    const auto roundTripCfg = ParseMusicConfig(SerializeMusicConfig(mcfg));
    CHECK(roundTripCfg.source == MusicSource::Wallpaper);
    CHECK(std::abs(roundTripCfg.volume - 0.42) < 0.001);
    CHECK(roundTripCfg.loopMode == LoopMode::Shuffle);
    CHECK(roundTripCfg.playWhenCovered && !roundTripCfg.showInIsland);
    CHECK(roundTripCfg.tracks.size() == 1 && roundTripCfg.folders.size() == 1);

    const auto wpResolved = ResolvePlaylist(roundTripCfg, dir);
    CHECK(wpResolved.size() == 2); // beta first (explicit), then alpha from folder without duplicating beta
    CHECK(wpResolved[0].title == L"Custom Beta" && wpResolved[1].title == L"alpha");

    const auto trackAJson = std::wstring(winrt::Windows::Data::Json::JsonValue::CreateStringValue(trackA.native()).Stringify());
    const auto musicSubJson = std::wstring(winrt::Windows::Data::Json::JsonValue::CreateStringValue(musicSub.native()).Stringify());
    SaveText(dir / "music_library.json",
             L"{\"playlists\":[{\"id\":\"p1\",\"name\":\"Focus\",\"tracks\":[{\"path\":" + trackAJson +
                 L",\"title\":\"Focus Alpha\"}]},{\"id\":\"p2\",\"name\":\"Chill\",\"folders\":[" + musicSubJson + L"]}]}");
    MusicConfig globalP1;
    globalP1.source = MusicSource::Global;
    globalP1.globalPlaylistId = L"p1";
    const auto p1Tracks = ResolvePlaylist(globalP1, dir);
    CHECK(p1Tracks.size() == 1 && p1Tracks[0].title == L"Focus Alpha");

    MusicConfig globalAll;
    globalAll.source = MusicSource::Global;
    const auto allTracks = ResolvePlaylist(globalAll, dir);
    CHECK(allTracks.size() == 2 && allTracks[0].title == L"Focus Alpha" && allTracks[1].title == L"beta");

    MusicConfig noneCfg;
    noneCfg.source = MusicSource::None;
    CHECK(ResolvePlaylist(noneCfg, dir).empty() && noneCfg.OverridesPageAudio() && !noneCfg.UsesHostPlayer());

    const auto withMusic = LoadSelection(MakeSelection(page, L"{}", false, false, std::wstring(SerializeMusicConfig(globalP1).Stringify())));
    CHECK(withMusic.music.source == MusicSource::Global && withMusic.music.globalPlaylistId == L"p1");

    const std::wstring musicPresetPath = (dir / "preset.json").wstring();
    CHECK(BuildSettingsLaunchParameters(L"--apply", sampleSource, sampleValues, false, true, musicPresetPath, sampleDataArgs, launchParams, launchErr));
    CHECK(launchParams.find(L"--music-file") != std::wstring::npos);
    CHECK(BuildSettingsLaunchParameters(L"--music-cmd", L"", L"{\"op\":\"next\"}", false, false, L"", sampleDataArgs, launchParams, launchErr));
    CHECK(launchParams.find(L"--music-cmd") != std::wstring::npos);

    fs::remove(dir / "music_library.json");
    fs::remove(nonAudio);
    fs::remove(trackB);
    fs::remove(trackA);
    fs::remove(musicSub);
    fs::remove(page);
    fs::remove(source);
    fs::remove(dir);
    std::cout << "PASS: monitor union, power, 60% debounce, click/drag, stereo spectrum, project parsing, launch params, music playlists and file isolation\n";
}
