// Headless export timing probe:
//   pf_export_probe <project.pforge> <out.mp4> [start] [end] [audio override] [ui]
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "core/Project.h"
#include "dsp/Analysis.h"
#include "dsp/AudioClip.h"
#include "export/Exporter.h"
#include "export/FFmpeg.h"
#include "raylib.h"
#include "render/Renderer.h"

using namespace pf;

namespace {

int fail(const std::string &message) {
    std::printf("FAIL: %s\n", message.c_str());
    return 1;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 3) {
        std::printf("usage: pf_export_probe <project.pforge> <out> [start] [end] "
                    "[audio override]\n");
        return 2;
    }
    const std::string projectPath = argv[1];
    const std::string outputPath = argv[2];
    const double start = argc > 3 ? std::atof(argv[3]) : 0.0;
    const double end = argc > 4 ? std::atof(argv[4]) : 0.0;
    const std::string audioOverride = argc > 5 ? argv[5] : std::string();
    bool emulateUi = false;
    bool noFastStart = false;
    bool noAudio = false;
    for (int argument = 6; argument < argc; ++argument) {
        if (std::string(argv[argument]) == "ui") emulateUi = true;
        if (std::string(argv[argument]) == "nofaststart") noFastStart = true;
        if (std::string(argv[argument]) == "noaudio") noAudio = true;
    }

    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_HIDDEN);
    InitWindow(320, 240, "PulseForge export probe");
    if (!IsWindowReady()) return fail("no window / GL context");

    ShaderLibrary shaders;
    const std::string directory = Project::directoryOf(projectPath);
    shaders.setSearchPaths({directory + "/assets/shaders", directory + "/assets", directory,
                            "assets/shaders", "assets", "."});
    Project project;
    std::string error;
    if (!project.load(projectPath, &error, &shaders)) return fail(error);
    if (noFastStart) project.output.fastStart = false;
    if (noAudio) {
        const int sink = project.graph.audioSinkNodeId();
        if (sink > 0) project.graph.disconnectInput(sink, 0);
    }

    Renderer renderer;
    if (!renderer.init(&error)) return fail("renderer init: " + error);

    const std::string mediaPath =
        audioOverride.empty() ? project.audio.path : audioOverride;
    if (mediaPath.empty()) return fail("project has no media; pass an audio override");
    const MediaInfo probe = ffmpeg::probe(mediaPath);
    const int rate = std::clamp(probe.ok && probe.sampleRate > 0 ? probe.sampleRate
                                                                : project.audio.sampleRate,
                                8000, kMaxImportedAudioSampleRate);
    const int channels =
        importedAudioChannels(probe.ok ? probe.channels : project.audio.channels);
    AudioClip clip;
    if (!clip.load(mediaPath, rate, &error, channels)) return fail("audio: " + error);
    project.audio.path = mediaPath;
    applyMediaProbe(project.audio, clip.duration(), clip.sampleRate(), clip.channels(),
                    probe.codec, probe.bitRate, probe.fileSize);
    const AnalysisPtr analysis =
        analyzeAudio(*clip.buffer(), AnalysisSettings{}, {}, clip.buffer());

    ExportRequest request;
    request.outputPath = outputPath;
    request.overwrite = true;
    request.startTime = start;
    request.endTime = end;
    std::printf("project=%s audio=%.2fs@%dHz output=%s range=%.3f..%.3f\n",
                projectPath.c_str(), clip.duration(), clip.sampleRate(), outputPath.c_str(),
                start, end);
    std::fflush(stdout);

    using Clock = std::chrono::steady_clock;
    auto lastPrint = Clock::now();
    double lastUiDraw = 0.0;
    const bool ok = Exporter::run(
        renderer, project, request, clip.buffer(), analysis,
        [&](const ExportProgress &progress) {
            const auto now = Clock::now();
            if (emulateUi && (GetTime() - lastUiDraw >= 0.08 ||
                              progress.status == "done")) {
                lastUiDraw = GetTime();
                BeginDrawing();
                ClearBackground(BLACK);
                DrawText(Exporter::progressText(progress).c_str(), 10, 10, 16, WHITE);
                EndDrawing();
            }
            if (now - lastPrint < std::chrono::milliseconds(500) &&
                progress.status != "done") {
                return;
            }
            lastPrint = now;
            std::printf("%s\n", Exporter::progressText(progress).c_str());
            std::fflush(stdout);
        },
        []() { return false; }, &error);

    renderer.shutdown();
    CloseWindow();
    if (!ok) return fail(error);
    const MediaInfo output = ffmpeg::probe(outputPath);
    std::printf("done duration=%.3fs size=%lld bytes codec=%s\n", output.duration,
                output.fileSize, output.codec.c_str());
    return 0;
}
