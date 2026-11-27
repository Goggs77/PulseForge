#include "regression_samples.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/AsyncJob.h"
#include "core/GraphPlacement.h"
#include "core/MediaMetadata.h"
#include "core/MorphMask.h"
#include "core/Project.h"
#include "core/EvaluationCache.h"
#include "core/PureFunction.h"
#include "core/Registry.h"
#include "core/Sorting.h"
#include "dsp/Analysis.h"
#include "export/Exporter.h"
#include "export/FFmpeg.h"
#include "raylib.h"
#include "render/Renderer.h"

#ifndef PF_TEST_ASSET_DIR
#define PF_TEST_ASSET_DIR "tests/shaders"
#endif

#ifndef PF_TEST_OUTPUT_DIR
#define PF_TEST_OUTPUT_DIR "regression_samples"
#endif

#ifndef PF_FAKE_FFMPEG_EXE
#define PF_FAKE_FFMPEG_EXE ""
#endif

namespace pf {
namespace {

using Clock = std::chrono::steady_clock;

struct SampleLog {
    std::ofstream file;
    std::string path;

    bool open(const std::string &name) {
        std::error_code error;
        const std::filesystem::path directory =
            std::filesystem::path(PF_TEST_OUTPUT_DIR) / "logs";
        std::filesystem::create_directories(directory, error);
        if (error) return false;
        path = (directory / (name + ".log")).string();
        file.open(path, std::ios::binary | std::ios::trunc);
        return file.good();
    }

    void line(const std::string &text) { file << text << '\n'; }
};

struct ExecutableOverride {
    ExecutableOverride() {
        ffmpeg::setExecutablePathsForTesting(PF_FAKE_FFMPEG_EXE, "");
    }
    ~ExecutableOverride() { ffmpeg::setExecutablePathsForTesting("", ""); }
};

std::string shaderPath(const char *name) {
    return (std::filesystem::path(PF_TEST_ASSET_DIR) / name).string();
}

std::shared_ptr<AudioBuffer> makeTone(int sampleRate = 48000, int channels = 2,
                                      double seconds = 1.0) {
    auto audio = std::make_shared<AudioBuffer>();
    audio->sampleRate = sampleRate;
    audio->channels = channels;
    audio->frameCount = std::max(2LL, static_cast<long long>(std::llround(seconds * sampleRate)));
    audio->samples.resize(static_cast<size_t>(audio->frameCount) *
                          static_cast<size_t>(channels));
    for (long long frame = 0; frame < audio->frameCount; ++frame) {
        const float sample =
            0.42f * std::sin(6.28318530718f * 220.0f * static_cast<float>(frame) / sampleRate);
        for (int channel = 0; channel < channels; ++channel) {
            audio->samples[static_cast<size_t>(frame) * channels + channel] =
                sample * (1.0f - 0.07f * static_cast<float>(channel));
        }
    }
    return audio;
}

std::shared_ptr<AudioBuffer> makeSweepTone(int sampleRate = 48000, int channels = 2,
                                           double seconds = 1.0) {
    auto audio = std::make_shared<AudioBuffer>();
    audio->sampleRate = sampleRate;
    audio->channels = channels;
    audio->frameCount = std::max(2LL, static_cast<long long>(std::llround(seconds * sampleRate)));
    audio->samples.resize(static_cast<size_t>(audio->frameCount) *
                          static_cast<size_t>(channels));
    double phase = 0.0;
    for (long long frame = 0; frame < audio->frameCount; ++frame) {
        const double time = static_cast<double>(frame) / sampleRate;
        const double frequency = time < seconds * 0.5 ? 180.0 : 7200.0;
        phase += 6.28318530718 * frequency / sampleRate;
        const float sample = 0.42f * static_cast<float>(std::sin(phase));
        for (int channel = 0; channel < channels; ++channel) {
            audio->samples[static_cast<size_t>(frame) * channels + channel] =
                sample * (1.0f - 0.07f * static_cast<float>(channel));
        }
    }
    return audio;
}

void writeLittle16(std::ofstream &file, std::uint16_t value) {
    const char bytes[] = {static_cast<char>(value & 0xffu),
                          static_cast<char>((value >> 8) & 0xffu)};
    file.write(bytes, sizeof(bytes));
}

void writeLittle32(std::ofstream &file, std::uint32_t value) {
    const char bytes[] = {static_cast<char>(value & 0xffu),
                          static_cast<char>((value >> 8) & 0xffu),
                          static_cast<char>((value >> 16) & 0xffu),
                          static_cast<char>((value >> 24) & 0xffu)};
    file.write(bytes, sizeof(bytes));
}

bool writeChannelProbeWav(const std::filesystem::path &path, int sampleRate, int channels,
                          int frames) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) return false;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    const std::uint32_t dataBytes =
        static_cast<std::uint32_t>(frames * channels * sizeof(std::int16_t));
    file.write("RIFF", 4);
    writeLittle32(file, 36u + dataBytes);
    file.write("WAVEfmt ", 8);
    writeLittle32(file, 16);
    writeLittle16(file, 1);
    writeLittle16(file, static_cast<std::uint16_t>(channels));
    writeLittle32(file, static_cast<std::uint32_t>(sampleRate));
    writeLittle32(file, static_cast<std::uint32_t>(sampleRate * channels * 2));
    writeLittle16(file, static_cast<std::uint16_t>(channels * 2));
    writeLittle16(file, 16);
    file.write("data", 4);
    writeLittle32(file, dataBytes);
    for (int frame = 0; frame < frames; ++frame) {
        for (int channel = 0; channel < channels; ++channel) {
            const float value = static_cast<float>(channel + 1) / (channels + 1);
            writeLittle16(file, static_cast<std::uint16_t>(
                                     static_cast<std::int16_t>(std::llround(value * 30000.0f))));
        }
    }
    return file.good();
}

Graph makeAudioBridge();

Project makeProject(const std::string &name, Graph graph, const std::string &audioPath) {
    Project project;
    project.name = name;
    project.video.width = 128;
    project.video.height = 96;
    project.video.fps = 60.0;
    project.video.useAudioDuration = false;
    project.video.duration = 1.0;
    project.output = outputSpecForContainer("mp4");
    project.audio.path = audioPath;
    project.audio.duration = 1.0;
    project.audio.sampleRate = 48000;
    project.audio.channels = 2;
    project.graph = std::move(graph);
    return project;
}

std::optional<Project> persistSample(SampleLog &log, const std::string &name, Project project,
                                     Renderer &renderer, std::string *detail) {
    std::error_code error;
    const std::filesystem::path directory =
        std::filesystem::path(PF_TEST_OUTPUT_DIR) / "projects";
    std::filesystem::create_directories(directory, error);
    if (error) {
        if (detail) *detail = "could not create sample project directory";
        return std::nullopt;
    }
    const std::string path = (directory / (name + ".pforge")).string();
    std::string saveError;
    if (!project.save(path, &saveError)) {
        if (detail) *detail = "could not save sample project: " + saveError;
        return std::nullopt;
    }
    log.line("project=" + path);
    Project loaded;
    std::string loadError;
    if (!loaded.load(path, &loadError, &renderer.shaders())) {
        if (detail) *detail = "could not load sample project: " + loadError;
        return std::nullopt;
    }
    return loaded;
}

int portIndex(const Node &node, const std::string &name) {
    const std::vector<PortDesc> &ports = node.inputPorts();
    for (size_t i = 0; i < ports.size(); ++i) {
        if (ports[i].name == name) return static_cast<int>(i);
    }
    return -1;
}

int portBindingIndex(const Node &node, const std::string &binding) {
    const std::vector<PortDesc> &ports = node.inputPorts();
    for (size_t i = 0; i < ports.size(); ++i) {
        if (ports[i].identity() == binding) return static_cast<int>(i);
    }
    return -1;
}

Color samplePixel(const ImageBufferPtr &image) {
    if (!image || !image->valid()) return BLACK;
    Image pixels = LoadImageFromTexture(image->texture.texture);
    const Color color = GetImageColor(pixels, image->width / 2, image->height / 2);
    UnloadImage(pixels);
    return color;
}

std::vector<Color> copyPixels(const ImageBufferPtr &image) {
    std::vector<Color> pixels;
    if (!image || !image->valid()) return pixels;
    Image source = LoadImageFromTexture(image->texture.texture);
    Color *colors = LoadImageColors(source);
    if (colors) {
        pixels.assign(colors, colors + static_cast<size_t>(source.width) * source.height);
        UnloadImageColors(colors);
    }
    UnloadImage(source);
    return pixels;
}

int changedPixels(const std::vector<Color> &a, const std::vector<Color> &b, int threshold = 3) {
    if (a.size() != b.size()) return -1;
    int changed = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::abs(static_cast<int>(a[i].r) - static_cast<int>(b[i].r)) > threshold ||
            std::abs(static_cast<int>(a[i].g) - static_cast<int>(b[i].g)) > threshold ||
            std::abs(static_cast<int>(a[i].b) - static_cast<int>(b[i].b)) > threshold) {
            ++changed;
        }
    }
    return changed;
}

void logNodeProfile(SampleLog &log, const Graph &graph) {
    log.line("graph.audio_regions=" + std::to_string(graph.lastAudioRateRegions) +
             " graph.audio_regions_evaluated=" +
             std::to_string(graph.lastAudioRateRegionsEvaluated) +
             " graph.audio_samples=" + std::to_string(graph.lastAudioRateSamples) +
             " graph.audio_ms=" + std::to_string(graph.lastAudioRateMs));
    for (const Node &node : graph.nodes) {
        log.line("node id=" + std::to_string(node.id) + " kind=" + node.kind +
                 " title=" + node.displayTitle() + " eval_ms=" +
                 std::to_string(node.lastEvalMs) + " audio_frames=" +
                 std::to_string(node.audioRenderFrames) + " runs_audio_rate=" +
                 std::to_string(node.runsAudioRate ? 1 : 0) + " status=" + node.status);
        if (node.audioRenderOutput) {
            log.line("  audio_buffer frames=" +
                     std::to_string(node.audioRenderOutput->frameCount) +
                     " start=" + std::to_string(node.audioRenderOutput->startFrame) +
                     " rate=" + std::to_string(node.audioRenderOutput->sampleRate) +
                     " samples=" + std::to_string(node.audioRenderOutput->samples.size()) +
                     " write=" + std::to_string(node.audioRenderWrite));
        }
    }
}

double audioRms(const AudioBuffer *buffer) {
    if (!buffer || buffer->samples.empty()) return 0.0;
    double sum = 0.0;
    for (float sample : buffer->samples) sum += static_cast<double>(sample) * sample;
    return std::sqrt(sum / buffer->samples.size());
}

std::string runDynamicsIsolation(Renderer &renderer, SampleLog &log,
                                 const std::string &audioPath) {
    Graph graph;
    Node *dynamics = graph.addNode("dsp.dynamics", 100, 0);
    Node *output = graph.addNode("out.audio", 300, 0);
    if (!dynamics || !output || !graph.connect(dynamics->id, 0, output->id, 0)) {
        return "could not build sample";
    }
    const int dynamicsId = dynamics->id;
    std::string detail;
    auto loaded = persistSample(log, "01_dynamics_unconnected_input",
                                makeProject("Dynamics unconnected input", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone();
    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.audioTime = 0.25;
    ctx.frame = 15;
    ctx.time = 0.25;
    const auto start = Clock::now();
    loaded->graph.evaluate(ctx);
    const double elapsed =
        std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    const Node *node = loaded->graph.find(dynamicsId);
    log.line("eval_ms=" + std::to_string(elapsed));
    log.line("audio_route=" + std::to_string(static_cast<int>(Exporter::audioRoute(*loaded))));
    logNodeProfile(log, loaded->graph);
    if (node && node->audioRenderOutput && node->audioRenderOutput->frameCount > 0) {
        return "unconnected Dynamics consumed project audio";
    }
    return {};
}

std::string runBandIsolation(Renderer &renderer, SampleLog &log,
                             const std::string &audioPath) {
    Graph graph;
    Node *band = graph.addNode("dsp.band", 100, 0);
    if (!band) return "could not build sample";
    const int bandId = band->id;
    std::string detail;
    auto loaded = persistSample(log, "02_band_unconnected_analysis",
                                makeProject("Band unconnected analysis", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone();
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.analysis = analysis;
    ctx.audioTime = 0.5;
    ctx.frame = 30;
    ctx.time = 0.5;
    const auto start = Clock::now();
    loaded->graph.evaluate(ctx);
    log.line("eval_ms=" +
             std::to_string(std::chrono::duration<double, std::milli>(Clock::now() - start)
                                .count()));
    logNodeProfile(log, loaded->graph);
    const Node *node = loaded->graph.find(bandId);
    const float value = node && !node->outputs.empty() ? node->outputs[0].scalar : 0.0f;
    log.line("output=" + std::to_string(value));
    if (std::fabs(value) > 1.0e-6f) return "unconnected Band consumed project analysis";
    return {};
}

std::string runShaderIsolation(Renderer &renderer, SampleLog &log,
                               const std::string &audioPath) {
    Graph graph;
    Node *shader = graph.addNode("render.shader", 100, 0);
    Node *video = graph.addNode("out.video", 300, 0);
    if (!shader || !video) return "could not build sample";
    shader->setText("shader", shaderPath("audio_probe.glsl"));
    std::string error;
    if (!Registry::applyShaderPorts(*shader, renderer.shaders(), &error)) return error;
    const int analysisPort = portIndex(*shader, "Analysis");
    log.line("analysis_port=" + std::to_string(analysisPort));
    if (analysisPort < 0) return "Shader audio uniforms do not expose an Analysis input";
    if (!graph.connect(shader->id, 0, video->id, 0)) return "could not connect Video Output";
    std::string detail;
    auto loaded = persistSample(log, "03_shader_unconnected_audio",
                                makeProject("Shader unconnected audio", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone();
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    EvalContext ctx;
    ctx.width = loaded->video.width;
    ctx.height = loaded->video.height;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.analysis = analysis;
    ctx.audioTime = 0.5;
    ctx.frame = 30;
    ctx.time = 0.5;
    const auto start = Clock::now();
    ImageBufferPtr image = renderer.renderFrame(loaded->graph, ctx, &error);
    const double elapsed =
        std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    log.line("eval_ms=" + std::to_string(elapsed));
    logNodeProfile(log, loaded->graph);
    if (!image) return error.empty() ? "Shader produced no image" : error;
    const Color pixel = samplePixel(image);
    log.line("centre_rgb=" + std::to_string(pixel.r) + "," + std::to_string(pixel.g) + "," +
             std::to_string(pixel.b));
    if (pixel.r > 3 || pixel.g > 3 || pixel.b > 3) {
        return "unconnected Shader received ambient audio analysis";
    }
    return {};
}

std::string runShaderOrder(Renderer &renderer, SampleLog &log,
                           const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *analyzer = graph.addNode("dsp.analyze", 120, 0);
    Node *spectrum = graph.addNode("render.spectrum", 260, 0);
    Node *shader = graph.addNode("render.shader", 420, 0);
    Node *video = graph.addNode("out.video", 600, 0);
    if (!source || !analyzer || !spectrum || !shader || !video) return "could not build sample";
    shader->setText("shader", shaderPath("audio_probe.glsl"));
    std::string error;
    if (!Registry::applyShaderPorts(*shader, renderer.shaders(), &error)) return error;
    if (!graph.connect(source->id, 0, analyzer->id, 0) ||
        !graph.connect(analyzer->id, 0, spectrum->id, 0) ||
        !graph.connect(spectrum->id, 0, shader->id, portIndex(*shader, "uPrev")) ||
        !graph.connect(shader->id, 0, video->id, 0)) {
        return "could not wire sample";
    }
    std::string detail;
    auto loaded = persistSample(log, "04_shader_texture_order",
                                makeProject("Shader texture order", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone();
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    EvalContext ctx;
    ctx.width = loaded->video.width;
    ctx.height = loaded->video.height;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.analysis = analysis;
    ctx.audioTime = 0.5;
    ctx.frame = 30;
    ctx.time = 0.5;
    const auto start = Clock::now();
    ImageBufferPtr image = renderer.renderFrame(loaded->graph, ctx, &error);
    log.line("eval_ms=" +
             std::to_string(std::chrono::duration<double, std::milli>(Clock::now() - start)
                                .count()));
    logNodeProfile(log, loaded->graph);
    if (!image) return error.empty() ? "Shader order sample produced no image" : error;
    const Color pixel = samplePixel(image);
    log.line("centre_rgb=" + std::to_string(pixel.r) + "," + std::to_string(pixel.g) + "," +
             std::to_string(pixel.b));
    if (pixel.r > 3 || pixel.g > 3 || pixel.b > 3) {
        return "unconnected Shader observed a previously uploaded analysis texture";
    }
    return {};
}

std::string runSpectrumMotion(Renderer &renderer, SampleLog &log,
                              const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *dynamics = graph.addNode("dsp.dynamics", 120, 0);
    Node *analyzer = graph.addNode("dsp.analyze", 260, 0);
    Node *spectrum = graph.addNode("render.spectrum", 400, 0);
    Node *video = graph.addNode("out.video", 580, 0);
    if (!source || !dynamics || !analyzer || !spectrum || !video) {
        return "could not build sample";
    }
    dynamics->setBool("limiter", false);
    dynamics->setFloat("ratio", 1.0f);
    const std::vector<std::string> presets = Registry::spectrumPresetNames();
    const auto bars = std::find(presets.begin(), presets.end(), "bars");
    if (bars == presets.end()) return "bars preset is missing";
    spectrum->setInt("preset", static_cast<int>(bars - presets.begin()));
    spectrum->setBool("useFeedback", false);
    Registry::applySpectrumPreset(*spectrum);
    const int analysisPort = portIndex(*spectrum, "Analysis");
    if (analysisPort < 0 || !graph.connect(source->id, 0, dynamics->id, 0) ||
        !graph.connect(dynamics->id, 0, analyzer->id, 0) ||
        !graph.connect(analyzer->id, 0, spectrum->id, analysisPort) ||
        !graph.connect(spectrum->id, 0, video->id, 0)) {
        return "could not wire sample";
    }
    std::string detail;
    auto loaded = persistSample(log, "33_spectrum_analysis_motion",
                                makeProject("Spectrum analysis motion", std::move(graph),
                                            audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeSweepTone();
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    const int analyzerId = analyzer->id;
    renderer.resetProjectState();
    struct RenderedSpectrum {
        std::vector<Color> pixels;
        AnalysisPtr analysis;
    };
    auto renderAt = [&](double time) {
        EvalContext ctx;
        ctx.width = loaded->video.width;
        ctx.height = loaded->video.height;
        ctx.fps = 60.0f;
        ctx.duration = 1.0;
        ctx.audio = audio;
        ctx.analysis = analysis;
        ctx.audioTime = time;
        ctx.time = time;
        ctx.frame = static_cast<int>(std::llround(time * 60.0));
        ctx.offline = false;
        std::string error;
        ImageBufferPtr image = renderer.renderFrame(loaded->graph, ctx, &error);
        if (!image && !error.empty()) log.line("render_error=" + error);
        const Node *node = loaded->graph.find(analyzerId);
        return RenderedSpectrum{copyPixels(image), node ? node->runtimeAnalysis : AnalysisPtr{}};
    };
    const RenderedSpectrum early = renderAt(0.2);
    const RenderedSpectrum late = renderAt(0.8);
    const float *earlyRow = early.analysis ? early.analysis->spectrumRow(0.2) : nullptr;
    const float *lateRow = late.analysis ? late.analysis->spectrumRow(0.8) : nullptr;
    double rowDifference = 0.0;
    if (earlyRow && lateRow && early.analysis->spectrumBins == late.analysis->spectrumBins) {
        for (int bin = 0; bin < early.analysis->spectrumBins; ++bin) {
            rowDifference +=
                std::fabs(static_cast<double>(earlyRow[bin]) - lateRow[bin]);
        }
    }
    const int changed = changedPixels(early.pixels, late.pixels);
    log.line("analysis_row_delta=" + std::to_string(rowDifference) +
             " changed_pixels=" + std::to_string(changed) +
             " total_pixels=" + std::to_string(early.pixels.size()));
    logNodeProfile(log, loaded->graph);
    if (rowDifference < 0.1) return "the analysis data itself did not change over time";
    if (early.pixels.empty() || late.pixels.size() != early.pixels.size()) {
        return "could not read both rendered spectrum frames";
    }
    if (changed <= 0) return "a connected Spectrum kept the same rendered image";
    return {};
}

std::string runScannerComments(Renderer &renderer, SampleLog &log,
                               const std::string &audioPath) {
    Graph graph;
    Node *shader = graph.addNode("render.shader", 80, 0);
    if (!shader) return "could not build sample";
    shader->setText("shader", shaderPath("scan_comments.glsl"));
    const int shaderId = shader->id;
    std::string error;
    if (!Registry::applyShaderPorts(*shader, renderer.shaders(), &error)) return error;
    std::string detail;
    auto loaded = persistSample(log, "05_shader_comment_ports",
                                makeProject("Shader comment ports", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const Node *node = loaded->graph.find(shaderId);
    if (!node) return "Shader missing after load";
    std::vector<std::string> names;
    for (const PortDesc &port : node->inputPorts()) names.push_back(port.name);
    for (const std::string &name : names) log.line("port=" + name);
    const bool hasCommentPort =
        std::find(names.begin(), names.end(), "uInput2") != names.end() ||
        std::find(names.begin(), names.end(), "uColorA") != names.end() ||
        std::find(names.begin(), names.end(), "uSpectrum") != names.end() ||
        std::find(names.begin(), names.end(), "uWaveform") != names.end() ||
        std::find(names.begin(), names.end(), "Analysis") != names.end() ||
        std::find(names.begin(), names.end(), "Beat") != names.end();
    if (hasCommentPort) return "shader comment generated a hidden input port";
    return {};
}

std::string runScannerSpacing(Renderer &renderer, SampleLog &log,
                              const std::string &audioPath) {
    Graph graph;
    Node *shader = graph.addNode("render.shader", 80, 0);
    if (!shader) return "could not build sample";
    shader->setText("shader", shaderPath("scan_spacing.glsl"));
    const int shaderId = shader->id;
    std::string error;
    if (!Registry::applyShaderPorts(*shader, renderer.shaders(), &error)) return error;
    std::string detail;
    auto loaded = persistSample(log, "06_shader_uniform_spacing",
                                makeProject("Shader uniform spacing", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const Node *node = loaded->graph.find(shaderId);
    if (!node) return "Shader missing after load";
    std::vector<std::string> names;
    for (const PortDesc &port : node->inputPorts()) names.push_back(port.name);
    for (const std::string &name : names) log.line("port=" + name);
    const bool hasUser1 = std::find(names.begin(), names.end(), "uUser[1]") != names.end();
    const bool hasUser2 = std::find(names.begin(), names.end(), "uUser[2]") != names.end();
    if (!hasUser1 || !hasUser2) return "whitespace-qualified uUser slot was not discovered";
    return {};
}

std::string runScannerLiterals(Renderer &renderer, SampleLog &log,
                               const std::string &audioPath) {
    Graph graph;
    Node *shader = graph.addNode("render.shader", 80, 0);
    if (!shader) return "could not build sample";
    shader->setText("shader", shaderPath("scan_literals.glsl"));
    const int shaderId = shader->id;
    std::string error;
    if (!Registry::applyShaderPorts(*shader, renderer.shaders(), &error)) return error;
    std::string detail;
    auto loaded = persistSample(log, "07_shader_string_literals",
                                makeProject("Shader string literals", std::move(graph),
                                            audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const Node *node = loaded->graph.find(shaderId);
    if (!node) return "Shader missing after load";
    std::vector<std::string> names;
    for (const PortDesc &port : node->inputPorts()) names.push_back(port.name);
    for (const std::string &name : names) log.line("port=" + name);
    const bool hidden =
        std::find(names.begin(), names.end(), "Analysis") != names.end() ||
        std::find(names.begin(), names.end(), "Beat") != names.end() ||
        std::find(names.begin(), names.end(), "uSpectrum") != names.end();
    if (hidden) return "shader string literal generated a hidden graph port";
    return {};
}

std::string runRemap(Renderer &renderer, SampleLog &log, const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("math.constant", 0, 0);
    Node *shader = graph.addNode("render.shader", 160, 0);
    if (!source || !shader) return "could not build sample";
    const int sourceId = source->id;
    const int shaderId = shader->id;
    std::string detail;
    auto loaded = persistSample(log, "07_shader_link_remap",
                                makeProject("Shader link remap", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    Node *loadedShader = loaded->graph.find(shaderId);
    if (!loadedShader) return "Shader missing after load";
    loadedShader->setInputPorts({PortDesc{"uPrev", PortType::Image},
                                 PortDesc{"uUser[0]", PortType::Scalar},
                                 PortDesc{"uUser[1]", PortType::Scalar}});
    if (!loaded->graph.connect(sourceId, 0, loadedShader->id, 1)) {
        return "could not seed link";
    }
    const std::vector<PortDesc> previous = loadedShader->inputPorts();
    loadedShader->setInputPorts({PortDesc{"uPrev", PortType::Image},
                                 PortDesc{"uUser[1]", PortType::Scalar},
                                 PortDesc{"uUser[0]", PortType::Scalar}});
    loaded->graph.remapInputLinks(loadedShader->id, previous);
    const Link *link = loaded->graph.findInputLink(loadedShader->id, 2);
    log.line("remapped_to_port=" + std::to_string(link ? link->toPort : -1));
    if (!link || loadedShader->inputPorts()[static_cast<size_t>(link->toPort)].identity() !=
                     "uUser[0]") {
        return "Shader links were not remapped by uniform name";
    }
    return {};
}

std::string runSourceEndPadding(Renderer &renderer, SampleLog &log,
                                const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *adc = graph.addNode("dsp.adc", 120, 0);
    Node *dac = graph.addNode("dsp.dac", 260, 0);
    Node *output = graph.addNode("out.audio", 400, 0);
    if (!source || !adc || !dac || !output || !graph.connect(source->id, 0, adc->id, 0) ||
        !graph.connect(adc->id, 0, dac->id, 0) ||
        !graph.connect(adc->id, 1, dac->id, 1) || !graph.connect(dac->id, 0, output->id, 0)) {
        return "could not build sample";
    }
    const int dacId = dac->id;
    std::string detail;
    auto loaded = persistSample(log, "08_audio_end_silence_padding",
                                makeProject("Audio end padding", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone(48000, 2, 0.1);
    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 2.0;
    ctx.audio = audio;
    ctx.audioTime = 1.0;
    ctx.frame = 60;
    ctx.time = 1.0;
    ctx.offline = true;
    const auto start = Clock::now();
    if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
    log.line("eval_ms=" +
             std::to_string(std::chrono::duration<double, std::milli>(Clock::now() - start)
                                .count()));
    logNodeProfile(log, loaded->graph);
    const Node *node = loaded->graph.find(dacId);
    if (!node || !node->audioRenderOutput) return "DAC produced no frame past audio end";
    const double rms = audioRms(node->audioRenderOutput.get());
    log.line("frames=" + std::to_string(node->audioRenderOutput->frameCount) +
             " rms=" + std::to_string(rms));
    if (node->audioRenderOutput->frameCount != 800 || rms > 1.0e-6) {
        return "audio-rate output was truncated or filled past the source end";
    }
    return {};
}

std::string runExportIsolation(Renderer &renderer, SampleLog &log,
                               const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *adc = graph.addNode("dsp.adc", 100, 0);
    Node *ring = graph.addNode("mod.ringbuffer", 220, 0);
    Node *dac = graph.addNode("dsp.dac", 360, 0);
    Node *output = graph.addNode("out.audio", 500, 0);
    if (!source || !adc || !ring || !dac || !output ||
        !graph.connect(source->id, 0, adc->id, 0) ||
        !graph.connect(adc->id, 0, ring->id, 0) ||
        !graph.connect(ring->id, 2, dac->id, 0) ||
        !graph.connect(adc->id, 1, dac->id, 1) ||
        !graph.connect(dac->id, 0, output->id, 0)) {
        return "could not build sample";
    }
    const int ringId = ring->id;
    ring->setFloat("sizeSeconds", 0.01f);
    ring->setFloat("speed", 0.7f);
    std::string detail;
    auto sample = persistSample(log, "09_export_state_isolation",
                                makeProject("Export state isolation", std::move(graph), audioPath),
                                renderer, &detail);
    if (!sample) return detail;
    Project cold = *sample;
    Project warm = *sample;
    const auto audio = makeTone();
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    EvalContext preview;
    preview.fps = 60.0f;
    preview.duration = 1.0;
    preview.audio = audio;
    preview.analysis = analysis;
    preview.audioTime = 0.2;
    preview.frame = 12;
    preview.time = 0.2;
    for (int i = 0; i < 3; ++i) warm.graph.evaluate(preview);
    AudioPtr coldTrack;
    AudioPtr warmTrack;
    std::string error;
    const auto start = Clock::now();
    if (!Exporter::renderOutputAudio(cold, audio, analysis, 0.0, 0.25, {}, {}, &coldTrack,
                                     &error) ||
        !Exporter::renderOutputAudio(warm, audio, analysis, 0.0, 0.25, {}, {}, &warmTrack,
                                     &error)) {
        return error;
    }
    log.line("render_ms=" +
             std::to_string(std::chrono::duration<double, std::milli>(Clock::now() - start)
                                .count()));
    log.line("cold_frames=" + std::to_string(coldTrack ? coldTrack->frameCount : -1) +
             " warm_frames=" + std::to_string(warmTrack ? warmTrack->frameCount : -1));
    if (!coldTrack || !warmTrack || coldTrack->frameCount != warmTrack->frameCount) {
        return "cold and warm exports produced different lengths";
    }
    double maxDiff = 0.0;
    for (size_t i = 0; i < coldTrack->samples.size(); ++i) {
        maxDiff = std::max(maxDiff, std::fabs(static_cast<double>(coldTrack->samples[i]) -
                                              warmTrack->samples[i]));
    }
    log.line("max_diff=" + std::to_string(maxDiff));
    if (maxDiff > 1.0e-7) return "preview state contaminated the export";
    return {};
}

std::string runAudioProgressUnits(Renderer &renderer, SampleLog &log,
                                  const std::string &audioPath) {
    Project project =
        makeProject("Audio progress units", makeAudioBridge(), audioPath);
    std::string detail;
    auto loaded = persistSample(log, "34_audio_progress_units", project, renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone(48000, 2, 1.0);
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    ExportProgress last;
    AudioPtr track;
    std::string error;
    if (!Exporter::renderOutputAudio(
            *loaded, audio, analysis, 0.0, 1.0,
            [&](const ExportProgress &progress) { last = progress; }, {}, &track, &error)) {
        return error;
    }
    const std::string text = Exporter::progressText(last);
    log.line("frame=" + std::to_string(last.frame) +
             " samples=" + std::to_string(last.audioSample) +
             " sample_count=" + std::to_string(last.audioSampleCount) +
             " sps=" + std::to_string(last.samplesPerSecond) +
             " remaining=" + std::to_string(last.remaining));
    log.line("text=" + text);
    if (last.status != "audio" || last.audioSampleCount != 48000 ||
        last.audioSample <= 0 || last.samplesPerSecond <= 0.0) {
        return "audio progress was not measured in samples";
    }
    if (text.find("sps") == std::string::npos ||
        text.find("eta") == std::string::npos || text.find("fps") != std::string::npos) {
        return "audio progress still used the video-frame FPS label";
    }
    return {};
}

std::string runBoundedAudioPadding(Renderer &renderer, SampleLog &log,
                                   const std::string &audioPath) {
    Project project =
        makeProject("Bounded audio padding", makeAudioBridge(), audioPath);
    project.video.useAudioDuration = false;
    project.video.duration = 2.0;
    project.audio.duration = 0.5;
    std::string detail;
    auto loaded = persistSample(log, "35_bounded_audio_padding", project, renderer, &detail);
    if (!loaded) return detail;
    ExportRequest request;
    request.outputPath = "bounded.mp4";
    const std::vector<std::string> args =
        Exporter::buildCommand(*loaded, request, 120, "rendered.wav");
    const std::string command = Exporter::describeCommand(args);
    bool padded = false;
    bool bounded = false;
    bool shortest = false;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i].rfind("apad=whole_dur=", 0) == 0) padded = true;
        if (args[i] == "-shortest") shortest = true;
        if (args[i] == "-t" && i + 1 < args.size()) {
            bounded = std::fabs(std::atof(args[i + 1].c_str()) - 2.0) < 1.0e-6;
        }
    }
    log.line("command=" + command);
    if (!padded || !bounded || shortest) {
        return "audio padding is unbounded or the output duration is missing";
    }
    return {};
}

std::string runFailedExport(Renderer &renderer, SampleLog &log,
                            const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *adc = graph.addNode("dsp.adc", 100, 0);
    Node *ring = graph.addNode("mod.ringbuffer", 220, 0);
    Node *dac = graph.addNode("dsp.dac", 360, 0);
    Node *output = graph.addNode("out.audio", 500, 0);
    if (!source || !adc || !ring || !dac || !output ||
        !graph.connect(source->id, 0, adc->id, 0) ||
        !graph.connect(adc->id, 0, ring->id, 0) ||
        !graph.connect(ring->id, 2, dac->id, 0) ||
        !graph.connect(adc->id, 1, dac->id, 1) ||
        !graph.connect(dac->id, 0, output->id, 0)) {
        return "could not build sample";
    }
    const int ringId = ring->id;
    std::string detail;
    auto loaded = persistSample(log, "10_failed_export_isolation",
                                makeProject("Failed export isolation", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone();
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    EvalContext preview;
    preview.fps = 60.0f;
    preview.duration = 1.0;
    preview.audio = audio;
    preview.analysis = analysis;
    preview.audioTime = 0.1;
    preview.frame = 6;
    preview.time = 0.1;
    loaded->graph.evaluate(preview);
    Node *loadedRing = loaded->graph.find(ringId);
    if (!loadedRing) return "Ringbuffer missing after load";
    const double phaseBefore = loadedRing->ringPhase;
    ExportRequest request;
    request.outputPath =
        (std::filesystem::path(PF_TEST_OUTPUT_DIR) / "projects" / "cancelled.mp4").string();
    request.overwrite = true;
    std::string error;
    const bool ok = Exporter::run(renderer, *loaded, request, audio, analysis, {}, []() {
        return true;
    }, &error);
    log.line("cancelled_ok=" + std::to_string(ok ? 1 : 0) + " error=" + error);
    log.line("phase_before=" + std::to_string(phaseBefore) +
             " phase_after=" + std::to_string(loadedRing->ringPhase));
    if (ok || std::fabs(loadedRing->ringPhase - phaseBefore) > 1.0e-12) {
        return "cancelled export mutated the editor graph";
    }
    return {};
}

std::string runPartialSeek(Renderer &renderer, SampleLog &log,
                           const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *output = graph.addNode("out.audio", 200, 0);
    if (!source || !output || !graph.connect(source->id, 0, output->id, 0)) {
        return "could not build sample";
    }
    std::string detail;
    auto loaded = persistSample(log, "11_partial_source_seek",
                                makeProject("Partial source seek", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    loaded->video.trimStart = 2.0;
    ExportRequest request;
    request.outputPath = "unused.mp4";
    request.startTime = 5.0;
    request.endTime = 6.0;
    const std::vector<std::string> args = Exporter::buildCommand(*loaded, request, 60);
    double seek = -1.0;
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == "-ss") seek = std::atof(args[i + 1].c_str());
    }
    log.line("seek=" + std::to_string(seek));
    if (std::fabs(seek - 7.0) > 1.0e-6) {
        return "partial Source export ignored request.startTime";
    }
    return {};
}

std::string runMultichannel(Renderer &renderer, SampleLog &log,
                            const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *dynamics = graph.addNode("dsp.dynamics", 200, 0);
    Node *output = graph.addNode("out.audio", 400, 0);
    if (!source || !dynamics || !output ||
        !graph.connect(source->id, 0, dynamics->id, 0) ||
        !graph.connect(dynamics->id, 0, output->id, 0)) {
        return "could not build sample";
    }
    Project project = makeProject("Multichannel monitor", std::move(graph), audioPath);
    project.audio.channels = 6;
    std::string detail;
    auto loaded = persistSample(log, "12_multichannel_monitor", project, renderer, &detail);
    if (!loaded) return detail;
    const int channels = Exporter::audioOutputChannels(*loaded);
    log.line("channels=" + std::to_string(channels));
    if (channels != 6) return "processed monitor channel inference lost channels";
    return {};
}

std::string runPersistentReset(Renderer &renderer, SampleLog &log,
                               const std::string &audioPath) {
    Graph sourceGraph;
    Node *sourceShader = sourceGraph.addNode("render.shader", 100, 0);
    Node *sourceVideo = sourceGraph.addNode("out.video", 300, 0);
    if (!sourceShader || !sourceVideo) return "could not build source sample";
    sourceShader->setText("shader", shaderPath("feedback_source.glsl"));
    sourceShader->setBool("useFeedback", true);
    std::string error;
    if (!Registry::applyShaderPorts(*sourceShader, renderer.shaders(), &error) ||
        !sourceGraph.connect(sourceShader->id, 0, sourceVideo->id, 0)) {
        return error.empty() ? "could not wire source sample" : error;
    }
    Project sourceProject =
        makeProject("Feedback source", std::move(sourceGraph), audioPath);
    EvalContext ctx;
    ctx.width = sourceProject.video.width;
    ctx.height = sourceProject.video.height;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ImageBufferPtr seeded = renderer.renderFrame(sourceProject.graph, ctx, &error);
    if (!seeded) return error;
    log.line("source_centre=" + std::to_string(samplePixel(seeded).r));
    renderer.resetProjectState();

    Graph probeGraph;
    Node *probeShader = probeGraph.addNode("render.shader", 100, 0);
    Node *probeVideo = probeGraph.addNode("out.video", 300, 0);
    if (!probeShader || !probeVideo) return "could not build probe sample";
    probeShader->setText("shader", shaderPath("feedback_probe.glsl"));
    probeShader->setBool("useFeedback", true);
    if (!Registry::applyShaderPorts(*probeShader, renderer.shaders(), &error) ||
        !probeGraph.connect(probeShader->id, 0, probeVideo->id, 0)) {
        return error.empty() ? "could not wire probe sample" : error;
    }
    std::string detail;
    auto loaded = persistSample(log, "13_persistent_feedback_reset",
                                makeProject("Feedback probe", std::move(probeGraph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    ctx.width = loaded->video.width;
    ctx.height = loaded->video.height;
    ImageBufferPtr image = renderer.renderFrame(loaded->graph, ctx, &error);
    if (!image) return error;
    const Color pixel = samplePixel(image);
    log.line("probe_centre_rgb=" + std::to_string(pixel.r) + "," + std::to_string(pixel.g) +
             "," + std::to_string(pixel.b));
    if (pixel.r > 3 || pixel.g > 3 || pixel.b > 3) {
        return "persistent feedback survived a project reset";
    }
    return {};
}

std::string runShaderMetadata(Renderer &renderer, SampleLog &log,
                              const std::string &audioPath) {
    Graph graph;
    Node *shader = graph.addNode("render.shader", 120, 0);
    if (!shader) return "could not build the Shader metadata sample";
    shader->setText("shader", shaderPath("metadata_ports.glsl"));
    const int shaderId = shader->id;
    std::string detail;
    auto loaded = persistSample(log, "08_shader_port_metadata",
                                makeProject("Shader port metadata", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    Node *node = loaded->graph.find(shaderId);
    if (!node) return "Shader disappeared after loading its metadata sample";
    if (node->inputPorts().size() != 10) {
        return "Shader metadata did not produce exactly the exposed ports";
    }
    struct Expected {
        const char *name;
        const char *binding;
        PortType type;
    };
    const Expected expected[] = {
        {"Image", "uPrev", PortType::Image},
        {"Mask", "uInput2", PortType::Image},
        {"Audio analysis", "analysis", PortType::Analysis},
        {"Drive", "uUser[0]", PortType::Scalar},
        {"Tint", "uColorA", PortType::Color},
        {"Motion", "uVector2", PortType::Vec2},
        {"Direction", "uVector3", PortType::Vec3},
        {"Weights", "uVector4", PortType::Vec4},
        {"Transform", "uMatrix", PortType::Matrix},
        {"Glow", "uColorC", PortType::Color},
    };
    for (size_t i = 0; i < node->inputPorts().size(); ++i) {
        const PortDesc &port = node->inputPorts()[i];
        log.line("port[" + std::to_string(i) + "]=" + port.name + " binding=" +
                 port.identity() + " type=" + portTypeName(port.type));
        if (port.name != expected[i].name || port.identity() != expected[i].binding ||
            port.type != expected[i].type) {
            return "Shader port metadata was not deserialized in declaration order";
        }
    }
    const Param *drive = node->find("uUser[0]");
    if (!drive || drive->label != "Drive" || std::fabs(drive->minValue - 0.25f) > 1.0e-6f ||
        std::fabs(drive->maxValue - 3.0f) > 1.0e-6f ||
        std::fabs(drive->value - 1.25f) > 1.0e-6f) {
        return "Shader scalar metadata did not create its named ranged parameter";
    }
    const Param *tint = node->find("colorA");
    const Param *glow = node->find("colorC");
    if (tint) {
        log.line("tint_rgba=" + std::to_string(tint->color.r) + "," +
                 std::to_string(tint->color.g) + "," + std::to_string(tint->color.b) + "," +
                 std::to_string(tint->color.a));
    }
    if (glow) {
        log.line("glow_rgba=" + std::to_string(glow->color.r) + "," +
                 std::to_string(glow->color.g) + "," + std::to_string(glow->color.b) + "," +
                 std::to_string(glow->color.a));
    }
    if (!tint || node->find("colorB") || tint->color.r != 0x10 || tint->color.g != 0x20 ||
        tint->color.b != 0x30 || tint->color.a != 0xFF || !glow ||
        glow->color.r != 0x40 || glow->color.g != 0x50 || glow->color.b != 0x60) {
        return "Shader colour parameters did not follow the exposed ports";
    }
    node->setFloat("uUser[0]", 2.0f);
    node->setColor("colorA", Color{0x11, 0x22, 0x33, 0xFF});
    const std::filesystem::path savePath =
        std::filesystem::path(PF_TEST_OUTPUT_DIR) / "projects" /
        "08_shader_port_metadata.pforge";
    std::string saveError;
    if (!loaded->save(savePath.string(), &saveError)) {
        return "could not reserialize Shader metadata parameters: " + saveError;
    }
    Project roundTrip;
    std::string loadError;
    if (!roundTrip.load(savePath.string(), &loadError, &renderer.shaders())) {
        return "could not reload Shader metadata parameters: " + loadError;
    }
    const Node *roundTripped = roundTrip.graph.find(shaderId);
    const Param *savedDrive = roundTripped ? roundTripped->find("uUser[0]") : nullptr;
    const Param *savedTint = roundTripped ? roundTripped->find("colorA") : nullptr;
    if (!savedDrive || std::fabs(savedDrive->value - 2.0f) > 1.0e-6f || !savedTint ||
        savedTint->color.r != 0x11 || savedTint->color.g != 0x22 ||
        savedTint->color.b != 0x33) {
        return "Shader metadata parameter values did not survive project serialization";
    }
    return {};
}

std::string runShaderMetadataFallback(Renderer &renderer, SampleLog &log,
                                      const std::string &audioPath) {
    Graph graph;
    Node *shader = graph.addNode("render.shader", 120, 0);
    if (!shader) return "could not build the Shader metadata fallback sample";
    shader->setText("shader", shaderPath("metadata_fallback.glsl"));
    const int shaderId = shader->id;
    std::string detail;
    auto loaded = persistSample(log, "09_shader_port_metadata_fallback",
                                makeProject("Shader metadata fallback", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    Node *node = loaded->graph.find(shaderId);
    if (!node) return "Shader disappeared after loading its fallback sample";
    for (const PortDesc &port : node->inputPorts()) {
        log.line("fallback_port=" + port.name + " binding=" + port.identity());
    }
    if (node->inputPorts().size() != 2 || node->inputPorts()[0].name != "uPrev" ||
        node->inputPorts()[1].name != "uUser[0]" ||
        node->inputPorts()[1].identity() != "uUser[0]") {
        return "Malformed Shader metadata did not fall back to legacy naming";
    }
    const Param *fallback = node->find("uUser[0]");
    if (!fallback || std::fabs(fallback->minValue) > 1.0e-6f ||
        std::fabs(fallback->maxValue - 1.0f) > 1.0e-6f) {
        return "Legacy Shader fallback did not use its default scalar range";
    }
    return {};
}

std::string runShaderLegacyPortSchema(Renderer &renderer, SampleLog &log,
                                      const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *analyzer = graph.addNode("dsp.analyze", 140, 0);
    Node *shader = graph.addNode("render.shader", 300, 0);
    Node *video = graph.addNode("out.video", 500, 0);
    if (!source || !analyzer || !shader || !video) {
        return "could not build the legacy Shader port sample";
    }
    shader->setText("shader", shaderPath("metadata_ports.glsl"));
    std::string error;
    if (!Registry::applyShaderPorts(*shader, renderer.shaders(), &error)) return error;
    const int analysisPort = portBindingIndex(*shader, "analysis");
    if (analysisPort < 0) return "metadata Shader has no Analysis binding";
    if (!graph.connect(source->id, 0, analyzer->id, 0) ||
        !graph.connect(analyzer->id, 0, shader->id, analysisPort) ||
        !graph.connect(shader->id, 0, video->id, 0)) {
        return "could not wire the legacy Shader port sample";
    }
    const int shaderId = shader->id;
    const int analyzerId = analyzer->id;
    Project project = makeProject("Legacy Shader port schema", std::move(graph), audioPath);
    const std::filesystem::path directory =
        std::filesystem::path(PF_TEST_OUTPUT_DIR) / "projects";
    const std::filesystem::path path = directory / "10_shader_legacy_port_schema.pforge";
    json::Value root = project.toJson(directory.string());
    root.set("version", 2);
    // Version 2 stored the old inferred Analysis index (1), while metadata
    // places Analysis after the two image ports (index 2).
    for (auto &entry : root.object) {
        if (entry.first != "connections") continue;
        for (json::Value &connection : entry.second.array) {
            if (connection["to"].asInt() == shaderId) connection.set("toPort", 1);
        }
    }
    std::error_code dirError;
    std::filesystem::create_directories(directory, dirError);
    if (dirError) return "could not create the legacy Shader sample directory";
    std::ofstream file(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!file.good()) return "could not write the legacy Shader port sample";
    file << json::write(root);
    file.close();
    log.line("project=" + path.string());

    Project loaded;
    std::string loadError;
    if (!loaded.load(path.string(), &loadError, &renderer.shaders())) {
        return "could not load the legacy Shader port sample: " + loadError;
    }
    Node *loadedShader = loaded.graph.find(shaderId);
    if (!loadedShader) return "legacy Shader sample lost its Shader block";
    const int migratedAnalysis = portBindingIndex(*loadedShader, "analysis");
    const Link *link =
        migratedAnalysis >= 0 ? loaded.graph.findInputLink(shaderId, migratedAnalysis) : nullptr;
    log.line("old_to_port=1 new_analysis_port=" + std::to_string(migratedAnalysis) +
             " migrated_from=" +
             std::to_string(link ? link->fromNode : -1));
    if (!link || link->fromNode != analyzerId || migratedAnalysis != analysisPort) {
        return "version 2 Shader port indexes were not migrated by metadata binding";
    }
    return {};
}

std::string runMorphMask(Renderer &renderer, SampleLog &log,
                         const std::string &audioPath) {
    const auto polygonIsConvex = [](const std::vector<Vector2> &points) {
        float sign = 0.0f;
        for (size_t i = 0; i < points.size(); ++i) {
            const Vector2 a = points[i];
            const Vector2 b = points[(i + 1) % points.size()];
            const Vector2 c = points[(i + 2) % points.size()];
            const float turn =
                (b.x - a.x) * (c.y - b.y) - (b.y - a.y) * (c.x - b.x);
            if (std::fabs(turn) <= 1.0e-6f) continue;
            if (sign == 0.0f) sign = turn;
            else if ((turn > 0.0f) != (sign > 0.0f)) return false;
        }
        return points.size() >= 3;
    };
    Graph graph;
    Node *morph = graph.addNode("render.morph_mask", 120, 0);
    Node *video = graph.addNode("out.video", 380, 0);
    if (!morph || !video || !graph.connect(morph->id, 0, video->id, 0)) {
        return "could not build the Morph Mask sample";
    }
    Param *region = morph->find("region");
    if (!region || region->kind != ParamKind::Region) {
        return "Morph Mask has no Region parameter";
    }
    constexpr Vector2 firstPoint{0.5f, 0.05f};
    constexpr Vector2 firstTangent{0.02f, 0.01f};
    region->regionPoints[0] = firstPoint;
    region->regionTangents[0] = firstTangent;
    const Color beforeInterior = morph->pcolor("interior");
    const Color beforeExterior = morph->pcolor("exterior");
    const Color beforeBoundary = morph->pcolor("boundaryColor");
    log.line("before_interior=" + std::to_string(beforeInterior.r) + "," +
             std::to_string(beforeInterior.g) + "," + std::to_string(beforeInterior.b) + "," +
             std::to_string(beforeInterior.a));
    log.line("before_exterior=" + std::to_string(beforeExterior.r) + "," +
             std::to_string(beforeExterior.g) + "," + std::to_string(beforeExterior.b) + "," +
             std::to_string(beforeExterior.a));
    log.line("before_boundary=" + std::to_string(beforeBoundary.r) + "," +
             std::to_string(beforeBoundary.g) + "," + std::to_string(beforeBoundary.b) + "," +
             std::to_string(beforeBoundary.a));
    const int morphId = morph->id;
    Project project = makeProject("Morph Mask render", std::move(graph), audioPath);
    project.video.width = 160;
    project.video.height = 90;
    project.video.useAudioDuration = false;
    project.video.duration = 1.0;
    std::string detail;
    auto loaded =
        persistSample(log, "50_morph_mask", std::move(project), renderer, &detail);
    if (!loaded) return detail;
    Node *node = loaded->graph.find(morphId);
    const Param *loadedRegion = node ? node->find("region") : nullptr;
    if (!loadedRegion || loadedRegion->regionPoints.size() != 10 ||
        loadedRegion->regionTangents.size() != 10 ||
        std::fabs(loadedRegion->regionPoints[0].x - firstPoint.x) > 1.0e-6f ||
        std::fabs(loadedRegion->regionPoints[0].y - firstPoint.y) > 1.0e-6f ||
        std::fabs(loadedRegion->regionTangents[0].x - firstTangent.x) > 1.0e-6f ||
        std::fabs(loadedRegion->regionTangents[0].y - firstTangent.y) > 1.0e-6f) {
        return "Morph Mask points or tangent vectors did not round trip";
    }
    if (node->pfloat("conv", -1.0f) != 0.0f || node->pfloat("scale", -1.0f) != 1.0f ||
        node->pfloat("smoothness", -1.0f) != 0.0f ||
        std::fabs(node->pfloat("interpolation", -1.0f) - 0.07f) > 1.0e-6f) {
        return "Morph Mask defaults changed";
    }
    if (node->inputPorts().size() != 6) {
        return "Morph Mask modulation ports are incomplete";
    }
    for (const PortDesc &port : node->inputPorts()) {
        if (port.type != PortType::Scalar) {
            return "Morph Mask exposed a non-modulatable port";
        }
    }

    EvalContext ctx;
    ctx.width = 160;
    ctx.height = 90;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    std::string error;
    ImageBufferPtr image = renderer.renderFrame(loaded->graph, ctx, &error);
    if (!image) return error.empty() ? "Morph Mask produced no image" : error;
    Image pixels = LoadImageFromTexture(image->texture.texture);
    int redPixels = 0;
    for (int y = 0; y < pixels.height; ++y) {
        const unsigned char *row = static_cast<const unsigned char *>(pixels.data) +
                                   static_cast<size_t>(y) * pixels.width * 4;
        for (int x = 0; x < pixels.width; ++x) {
            const unsigned char *pixel = row + static_cast<size_t>(x) * 4;
            if (pixel[0] > 100 && pixel[0] > pixel[1] + 35 && pixel[0] > pixel[2] + 35) {
                ++redPixels;
            }
        }
    }
    const auto pixelAt = [&](int x, int y) {
        const unsigned char *pixel = static_cast<const unsigned char *>(pixels.data) +
                                     (static_cast<size_t>(y) * pixels.width + x) * 4;
        return Color{pixel[0], pixel[1], pixel[2], pixel[3]};
    };
    const Color centre = pixelAt(pixels.width / 2, pixels.height / 2);
    const Color corner = pixelAt(2, 2);
    log.line("points=" + std::to_string(loadedRegion->regionPoints.size()) +
             " tangents=" + std::to_string(loadedRegion->regionTangents.size()) +
             " red_pixels=" + std::to_string(redPixels) +
             " centre=" + std::to_string(centre.r) + "," + std::to_string(centre.g) + "," +
             std::to_string(centre.b) + " corner=" + std::to_string(corner.r) + "," +
             std::to_string(corner.g) + "," + std::to_string(corner.b));
    UnloadImage(pixels);
    if (centre.r < 235 || centre.g < 235 || centre.b < 235) {
        return "Morph Mask interior did not use the default white";
    }
    if (corner.r > 18 || corner.g > 18 || corner.b > 18) {
        return "Morph Mask exterior did not use the default black";
    }
    if (redPixels < 30) {
        return "Morph Mask boundary did not use the default red";
    }
    const MorphMaskGeometry straight =
        evaluateMorphMask(*loadedRegion, 0.0f, 1.0f, 0.0f, 0.0f, 0);
    const MorphMaskGeometry smooth =
        evaluateMorphMask(*loadedRegion, 0.0f, 1.0f, 1.0f, 0.07f, 0);
    const MorphMaskGeometry convexed =
        evaluateMorphMask(*loadedRegion, 1.0f, 1.0f, 0.0f, 0.0f, 0);
    const MorphMaskGeometry maximumInterpolation =
        evaluateMorphMask(*loadedRegion, 0.0f, 1.0f, 1.0f, 1.0f, 0);
    const MorphMaskGeometry scaled =
        evaluateMorphMask(*loadedRegion, 0.0f, 2.0f, 0.0f, 0.0f, 0);
    bool tangentUntouched = convexed.tangents.size() == loadedRegion->regionTangents.size();
    for (size_t i = 0; tangentUntouched && i < convexed.tangents.size(); ++i) {
        tangentUntouched =
            std::fabs(convexed.tangents[i].x - loadedRegion->regionTangents[i].x) <= 1.0e-6f &&
            std::fabs(convexed.tangents[i].y - loadedRegion->regionTangents[i].y) <= 1.0e-6f;
    }
    bool convexityChangedPoints = false;
    for (size_t i = 0; i < convexed.points.size(); ++i) {
        if (std::fabs(convexed.points[i].x - straight.points[i].x) > 1.0e-5f ||
            std::fabs(convexed.points[i].y - straight.points[i].y) > 1.0e-5f) {
            convexityChangedPoints = true;
            break;
        }
    }
    const bool fullyConvex = polygonIsConvex(convexed.points);
    Param degenerate = *loadedRegion;
    degenerate.regionPoints = {
        {0.2f, 0.2f}, {0.5f, 0.2f}, {0.8f, 0.2f},
        {0.8f, 0.8f}, {0.2f, 0.8f},
    };
    degenerate.regionTangents.assign(degenerate.regionPoints.size(), Vector2{});
    normalizeMorphMask(&degenerate);
    const MorphMaskGeometry filteredSpur =
        evaluateMorphMask(degenerate, 1.0f, 1.0f, 0.0f, 0.0f, 0);

    degenerate.regionPoints = {
        {0.5f, 0.5f}, {0.2f, 0.2f}, {0.5f, 0.2f}, {0.5f, 0.5f},
        {0.2f, 0.5f}, {0.5f, 0.5f}, {0.8f, 0.5f}, {0.8f, 0.8f},
        {0.5f, 0.8f},
    };
    degenerate.regionTangents.assign(degenerate.regionPoints.size(), Vector2{});
    normalizeMorphMask(&degenerate);
    const MorphMaskGeometry sharedVertex =
        evaluateMorphMask(degenerate, 1.0f, 1.0f, 0.0f, 0.0f, 0);
    log.line("degenerate_spur_convex=" + std::to_string(polygonIsConvex(filteredSpur.points)) +
             " shared_vertex_convex=" +
             std::to_string(polygonIsConvex(sharedVertex.points)));
    const float straightRadius =
        std::hypot(straight.points[0].x - straight.centre.x,
                   straight.points[0].y - straight.centre.y);
    const float scaledRadius =
        std::hypot(scaled.points[0].x - scaled.centre.x,
                   scaled.points[0].y - scaled.centre.y);
    log.line("boundary_straight=" + std::to_string(straight.boundary.size()) +
             " boundary_smooth=" + std::to_string(smooth.boundary.size()) +
             " boundary_max=" + std::to_string(maximumInterpolation.boundary.size()) +
             " scale_ratio=" + std::to_string(scaledRadius / std::max(1.0e-6f, straightRadius)));
    if (straight.boundary.size() != 10 || straight.points.size() != 10 ||
        smooth.boundary.size() != 80 || !tangentUntouched ||
        !convexityChangedPoints || !fullyConvex ||
        !polygonIsConvex(filteredSpur.points) || !polygonIsConvex(sharedVertex.points) ||
        maximumInterpolation.boundary.size() != 1000 ||
        std::fabs(scaledRadius - straightRadius * 2.0f) > 1.0e-4f) {
        return "Morph Mask morph stages did not preserve their stated semantics";
    }

    node->setFloat("blur", 12.0f);
    image = renderer.renderFrame(loaded->graph, ctx, &error);
    if (!image) return error.empty() ? "Morph Mask blur produced no image" : error;
    pixels = LoadImageFromTexture(image->texture.texture);
    int blurredRedPixels = 0;
    for (int y = 0; y < pixels.height; ++y) {
        const unsigned char *row = static_cast<const unsigned char *>(pixels.data) +
                                   static_cast<size_t>(y) * pixels.width * 4;
        for (int x = 0; x < pixels.width; ++x) {
            const unsigned char *pixel = row + static_cast<size_t>(x) * 4;
            if (pixel[0] > 100 && pixel[0] > pixel[1] + 35 && pixel[0] > pixel[2] + 35) {
                ++blurredRedPixels;
            }
        }
    }
    UnloadImage(pixels);
    log.line("blur_red_pixels=" + std::to_string(blurredRedPixels));
    if (blurredRedPixels <= redPixels) {
        return "Morph Mask post blur did not spread the boundary";
    }
    return {};
}

std::string runMorphMaskSelfIntersection(Renderer &renderer, SampleLog &log,
                                         const std::string &audioPath) {
    Graph graph;
    Node *morph = graph.addNode("render.morph_mask", 120, 0);
    Node *video = graph.addNode("out.video", 380, 0);
    if (!morph || !video || !graph.connect(morph->id, 0, video->id, 0)) {
        return "could not build the self-intersecting Morph Mask sample";
    }
    Param *region = morph->find("region");
    if (!region) return "Morph Mask has no Region parameter";
    const std::vector<Vector2> bowTie = {
        {0.2f, 0.2f}, {0.8f, 0.8f}, {0.2f, 0.8f}, {0.8f, 0.2f},
    };
    region->regionPoints = bowTie;
    region->regionTangents.assign(bowTie.size(), Vector2{});
    morph->setFloat("smoothness", 0.0f);
    morph->setFloat("interpolation", 0.0f);
    morph->setBool("boundaryEnabled", false);
    const int morphId = morph->id;
    Project project = makeProject("Morph Mask self intersection", std::move(graph), audioPath);
    project.video.width = 200;
    project.video.height = 200;
    project.video.useAudioDuration = false;
    project.video.duration = 1.0;
    std::string detail;
    auto loaded = persistSample(log, "51_morph_mask_self_intersection", std::move(project),
                                renderer, &detail);
    if (!loaded) return detail;
    Node *node = loaded->graph.find(morphId);
    if (!node) return "self-intersecting Morph Mask lost its block";

    EvalContext ctx;
    ctx.width = 200;
    ctx.height = 200;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    std::string error;
    ImageBufferPtr image = renderer.renderFrame(loaded->graph, ctx, &error);
    if (!image) return error.empty() ? "self-intersecting Morph Mask produced no image" : error;
    Image pixels = LoadImageFromTexture(image->texture.texture);
    const auto inside = [&](float x, float y) {
        bool result = false;
        for (size_t i = 0, j = bowTie.size() - 1; i < bowTie.size(); j = i++) {
            const Vector2 a = bowTie[i];
            const Vector2 b = bowTie[j];
            if ((a.y > y) == (b.y > y)) continue;
            const float crossing = (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x;
            if (x < crossing) result = !result;
        }
        return result;
    };
    int compared = 0;
    int mismatches = 0;
    for (int gy = 1; gy <= 9; ++gy) {
        for (int gx = 1; gx <= 9; ++gx) {
            const float fx = static_cast<float>(gx) / 10.0f;
            const float fy = static_cast<float>(gy) / 10.0f;
            float nearestBoundary = 1.0e20f;
            for (size_t i = 0; i < bowTie.size(); ++i) {
                const Vector2 a = bowTie[i];
                const Vector2 b = bowTie[(i + 1) % bowTie.size()];
                const Vector2 segment{b.x - a.x, b.y - a.y};
                const float lengthSquared =
                    segment.x * segment.x + segment.y * segment.y;
                const float t = std::clamp(
                    ((fx - a.x) * segment.x + (fy - a.y) * segment.y) /
                        std::max(1.0e-8f, lengthSquared),
                    0.0f, 1.0f);
                const float dx = fx - (a.x + segment.x * t);
                const float dy = fy - (a.y + segment.y * t);
                nearestBoundary = std::min(nearestBoundary, std::sqrt(dx * dx + dy * dy));
            }
            if (nearestBoundary < 0.03f) continue;
            const int x = std::clamp(static_cast<int>(fx * pixels.width), 0, pixels.width - 1);
            const int y = std::clamp(static_cast<int>(fy * pixels.height), 0, pixels.height - 1);
            const unsigned char *pixel = static_cast<const unsigned char *>(pixels.data) +
                                         (static_cast<size_t>(y) * pixels.width + x) * 4;
            const bool renderedInside = pixel[0] > 180;
            ++compared;
            if (renderedInside != inside(fx, fy)) {
                ++mismatches;
                log.line("mismatch x=" + std::to_string(fx) + " y=" + std::to_string(fy) +
                         " rendered=" + std::to_string(renderedInside) +
                         " expected=" + std::to_string(inside(fx, fy)));
            }
        }
    }
    UnloadImage(pixels);
    log.line("compared=" + std::to_string(compared) +
             " mismatches=" + std::to_string(mismatches));
    if (compared < 30 || mismatches != 0) {
        return "self-intersecting Morph Mask did not follow even-odd coverage";
    }
    return {};
}

std::string runStaleFeatures(Renderer &renderer, SampleLog &log,
                             const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *analyzer = graph.addNode("dsp.analyze", 100, 0);
    Node *shader = graph.addNode("render.shader", 240, 0);
    Node *video = graph.addNode("out.video", 420, 0);
    if (!source || !analyzer || !shader || !video) return "could not build sample";
    const int sourceId = source->id;
    shader->setText("shader", shaderPath("feature_probe.glsl"));
    std::string error;
    if (!Registry::applyShaderPorts(*shader, renderer.shaders(), &error)) return error;
    const int analysisPort = portIndex(*shader, "Analysis");
    if (analysisPort < 0 || !graph.connect(source->id, 0, analyzer->id, 0) ||
        !graph.connect(analyzer->id, 0, shader->id, analysisPort) ||
        !graph.connect(shader->id, 0, video->id, 0)) {
        return "could not wire sample";
    }
    std::string detail;
    auto loaded = persistSample(log, "14_stale_audio_features",
                                makeProject("Stale audio features", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone();
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    EvalContext ctx;
    ctx.width = loaded->video.width;
    ctx.height = loaded->video.height;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.analysis = analysis;
    ctx.audioTime = 0.5;
    ctx.frame = 30;
    ctx.time = 0.5;
    ImageBufferPtr first = renderer.renderFrame(loaded->graph, ctx, &error);
    if (!first) return error;
    const Color firstPixel = samplePixel(first);
    Node *loadedSource = loaded->graph.find(sourceId);
    if (loadedSource) loadedSource->enabled = false;
    ctx.analysis.reset();
    ImageBufferPtr second = renderer.renderFrame(loaded->graph, ctx, &error);
    if (!second) return error;
    const Color secondPixel = samplePixel(second);
    log.line("first_rgb=" + std::to_string(firstPixel.r) + "," +
             std::to_string(firstPixel.g) + "," + std::to_string(firstPixel.b));
    log.line("second_rgb=" + std::to_string(secondPixel.r) + "," +
             std::to_string(secondPixel.g) + "," + std::to_string(secondPixel.b));
    if (secondPixel.r > 3 || secondPixel.g > 3 || secondPixel.b > 3) {
        return "audio scalar uniforms remained stale after analysis disappeared";
    }
    if (firstPixel.r <= 3) return "analysis-connected Shader feature probe stayed black";
    return {};
}

std::string runEncoderFailure(Renderer &renderer, SampleLog &log,
                              const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *analyzer = graph.addNode("dsp.analyze", 120, 0);
    Node *spectrum = graph.addNode("render.spectrum", 260, 0);
    Node *video = graph.addNode("out.video", 440, 0);
    if (!source || !analyzer || !spectrum || !video ||
        !graph.connect(source->id, 0, analyzer->id, 0) ||
        !graph.connect(analyzer->id, 0, spectrum->id, 0) ||
        !graph.connect(spectrum->id, 0, video->id, 0)) {
        return "could not build sample";
    }
    Project project = makeProject("Encoder finalization failure", std::move(graph), audioPath);
    project.video.width = 16;
    project.video.height = 16;
    project.video.fps = 1.0;
    project.video.duration = 1.0;
    std::string detail;
    auto loaded = persistSample(log, "15_ffmpeg_final_exit", project, renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone();
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    ExportRequest request;
    request.outputPath =
        (std::filesystem::path(PF_TEST_OUTPUT_DIR) / "projects" / "final_failure.mp4").string();
    request.overwrite = true;
    ExecutableOverride overridePaths;
    std::string error;
    const bool ok =
        Exporter::run(renderer, *loaded, request, audio, analysis, {}, {}, &error);
    log.line("ok=" + std::to_string(ok ? 1 : 0));
    log.line("error=" + error);
    const bool partialExists = std::filesystem::exists(request.outputPath);
    log.line("partial_output=" + std::to_string(partialExists ? 1 : 0));
    if (ok) return "final ffmpeg exit status was ignored";
    if (partialExists) return "failed export left its partial output file";
    return {};
}

std::string runFrameCoalescing(Renderer &renderer, SampleLog &log,
                               const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *adc = graph.addNode("dsp.adc", 100, 0);
    Node *ring = graph.addNode("mod.ringbuffer", 220, 0);
    if (!source || !adc || !ring || !graph.connect(source->id, 0, adc->id, 0) ||
        !graph.connect(adc->id, 0, ring->id, 0)) {
        return "could not build sample";
    }
    const int ringId = ring->id;
    std::string detail;
    auto loaded = persistSample(log, "16_same_frame_evaluation",
                                makeProject("Same frame evaluation", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone();
    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.audioTime = 0.25;
    ctx.frame = 15;
    ctx.time = 0.25;
    EvaluationCache cache;
    if (!cache.shouldEvaluate(ctx.frame, "same")) return "first frame was suppressed";
    loaded->graph.evaluate(ctx);
    Node *node = loaded->graph.find(ringId);
    if (!node) return "Ringbuffer missing after load";
    const double firstPhase = node->ringPhase;
    if (cache.shouldEvaluate(ctx.frame, "same")) return "identical frame was not coalesced";
    if (std::fabs(node->ringPhase - firstPhase) > 1.0e-12) {
        return "graph advanced without an evaluation";
    }
    log.line("phase_once=" + std::to_string(firstPhase));
    if (!cache.shouldEvaluate(ctx.frame, "parameter changed")) {
        return "changed graph key did not force evaluation";
    }
    loaded->graph.evaluate(ctx);
    log.line("phase_after_dirty=" + std::to_string(node->ringPhase));
    if (node->ringPhase <= firstPhase) return "dirty frame did not advance the audio region";
    return {};
}

std::string runDecodedChannels(Renderer &renderer, SampleLog &log,
                               const std::string &audioPath) {
    constexpr int kChannels = 6;
    constexpr int kFrames = 480;
    constexpr int kRate = 48000;
    const std::filesystem::path wav =
        std::filesystem::path(PF_TEST_OUTPUT_DIR) / "projects" / "six_channel_probe.wav";
    if (!writeChannelProbeWav(wav, kRate, kChannels, kFrames)) {
        return "could not write the multichannel probe";
    }
    Project project = makeProject("Decoded channels", {}, wav.string());
    project.audio.channels = kChannels;
    std::string detail;
    auto loaded = persistSample(log, "19_audio_decode_channels", project, renderer, &detail);
    if (!loaded) return detail;
    int decodedChannels = 0;
    std::vector<float> samples;
    std::string error;
    if (!ffmpeg::decodeAudioFloat(wav.string(), kRate, kChannels, &decodedChannels, &samples,
                                  &error)) {
        return "multichannel decode failed: " + error;
    }
    const long long frames =
        static_cast<long long>(samples.size()) / std::max(1, decodedChannels);
    log.line("decoded_channels=" + std::to_string(decodedChannels) +
             " frames=" + std::to_string(frames) + " samples=" +
             std::to_string(samples.size()));
    if (decodedChannels != kChannels || frames != kFrames) {
        return "decoder collapsed the source channel layout";
    }
    for (int channel = 0; channel < kChannels; ++channel) {
        const float sample = samples[static_cast<size_t>(channel)];
        const float expected =
            static_cast<float>(channel + 1) / (kChannels + 1) * (30000.0f / 32768.0f);
        log.line("channel_" + std::to_string(channel) + "=" + std::to_string(sample));
        if (std::fabs(sample - expected) > 0.01f) {
            return "decoder routed a channel to the wrong interleaved slot";
        }
    }
    return {};
}

std::string runDecodedBudget(Renderer &renderer, SampleLog &log,
                             const std::string &audioPath) {
    constexpr double kCompressedMiB = 90.0;
    constexpr double kDuration = 900.0;
    constexpr int kRate = 192000;
    constexpr int kChannels = 8;
    Project project = makeProject("Decoded budget", {}, audioPath);
    project.audio.duration = kDuration;
    project.audio.sampleRate = kRate;
    project.audio.channels = kChannels;
    project.audio.fileSize =
        static_cast<long long>(kCompressedMiB * 1024.0 * 1024.0);
    std::string detail;
    auto loaded = persistSample(log, "20_decoded_audio_budget", project, renderer, &detail);
    if (!loaded) return detail;
    const size_t estimate =
        estimatedDecodedAudioBytes(kDuration, kRate, kChannels);
    log.line("compressed_mib=" + std::to_string(kCompressedMiB));
    log.line("estimated_pcm_mib=" +
             std::to_string(static_cast<double>(estimate) / (1024.0 * 1024.0)));
    if (!decodedAudioExceedsBudget(kDuration, kRate, kChannels)) {
        return "compressed file size was used without a decoded PCM budget";
    }

    const std::filesystem::path wav =
        std::filesystem::path(PF_TEST_OUTPUT_DIR) / "projects" / "tiny_pcm_probe.wav";
    if (!writeChannelProbeWav(wav, 8000, 2, 128)) {
        return "could not write the decoder limit probe";
    }
    int channels = 0;
    std::vector<float> samples;
    std::string error;
    const bool decoded = ffmpeg::decodeAudioFloat(wav.string(), 8000, 2, &channels, &samples,
                                                  &error, 64);
    log.line("capped_decode_ok=" + std::to_string(decoded ? 1 : 0) + " error=" + error);
    if (decoded) return "decoder ignored its decoded PCM byte limit";
    return {};
}

std::string runAsyncCancellation(Renderer &renderer, SampleLog &log,
                                 const std::string &audioPath) {
    Project project = makeProject("Async cancellation", {}, audioPath);
    std::string detail;
    auto loaded = persistSample(log, "21_async_load_replacement", project, renderer, &detail);
    if (!loaded) return detail;

    AsyncJob<int> job;
    job.start([]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(140));
        return 1;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto replaceStart = Clock::now();
    job.start([]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return 2;
    });
    const double replaceMs =
        std::chrono::duration<double, std::milli>(Clock::now() - replaceStart).count();
    log.line("replacement_ms=" + std::to_string(replaceMs) +
             " abandoned=" + std::to_string(job.abandonedCount()));
    if (replaceMs > 100.0) return "replacing a load waited for the old decode";
    if (job.abandonedCount() != 1) return "the abandoned load was not retained";
    while (!job.ready()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const int result = job.take();
    job.reap();
    job.waitAll();
    log.line("replacement_result=" + std::to_string(result));
    if (result != 2) return "the replacement load did not complete independently";
    return {};
}

std::string runAudioDomains(Renderer &renderer, SampleLog &log,
                            const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *left = graph.addNode("dsp.dynamics", 120, -80);
    Node *right = graph.addNode("dsp.dynamics", 120, 80);
    Node *leftAdc = graph.addNode("dsp.adc", 260, -80);
    Node *rightAdc = graph.addNode("dsp.adc", 260, 80);
    Node *leftDac = graph.addNode("dsp.dac", 400, -80);
    Node *rightDac = graph.addNode("dsp.dac", 400, 80);
    Node *output = graph.addNode("out.audio", 540, 0);
    if (!source || !left || !right || !leftAdc || !rightAdc || !leftDac || !rightDac ||
        !output) {
        return "could not build sample";
    }
    left->setBool("limiter", false);
    right->setBool("limiter", false);
    left->setFloat("ratio", 1.0f);
    right->setFloat("ratio", 1.0f);
    left->setFloat("preGain", -18.0f);
    right->setFloat("preGain", 6.0f);
    const int leftDacId = leftDac->id;
    const int rightDacId = rightDac->id;
    bool wired = graph.connect(source->id, 0, left->id, 0) &&
                 graph.connect(source->id, 0, right->id, 0) &&
                 graph.connect(left->id, 0, leftAdc->id, 0) &&
                 graph.connect(right->id, 0, rightAdc->id, 0);
    for (int channel = 0; channel < 2 && wired; ++channel) {
        wired = graph.connect(leftAdc->id, channel, leftDac->id, channel) &&
                graph.connect(rightAdc->id, channel, rightDac->id, channel);
    }
    wired = wired && graph.connect(leftDac->id, 0, output->id, 0);
    if (!wired) return "could not wire sample";
    std::string detail;
    auto loaded = persistSample(log, "22_same_rate_adc_domains",
                                makeProject("Same-rate ADC domains", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone();
    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.audioTime = 0.25;
    ctx.time = 0.25;
    ctx.frame = 15;
    ctx.offline = true;
    if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
    log.line("regions=" + std::to_string(loaded->graph.lastAudioRateRegions) +
             " evaluated=" + std::to_string(loaded->graph.lastAudioRateRegionsEvaluated) +
             " samples=" + std::to_string(loaded->graph.lastAudioRateSamples));
    logNodeProfile(log, loaded->graph);
    const Node *first = loaded->graph.find(leftDacId);
    const Node *second = loaded->graph.find(rightDacId);
    if (loaded->graph.lastAudioRateRegions != 2) {
        return "independent ADC domains were merged into one audio region";
    }
    if (!first || !second || !first->audioRenderOutput || !second->audioRenderOutput) {
        return "one independent ADC domain produced no audio";
    }
    const AudioBuffer &a = *first->audioRenderOutput;
    const AudioBuffer &b = *second->audioRenderOutput;
    const float centreA = a.samples.empty() ? 0.0f : a.samples[a.samples.size() / 2];
    const float centreB = b.samples.empty() ? 0.0f : b.samples[b.samples.size() / 2];
    log.line("left_centre=" + std::to_string(centreA) +
             " right_centre=" + std::to_string(centreB));
    if (std::fabs(centreA - centreB) < 1.0e-4f) {
        return "independent domains received identical source state";
    }
    return {};
}

std::string runDacWithoutAudio(Renderer &renderer, SampleLog &log,
                               const std::string &audioPath) {
    Graph graph;
    Node *constant = graph.addNode("math.constant", 0, 0);
    Node *dac = graph.addNode("dsp.dac", 180, 0);
    Node *output = graph.addNode("out.audio", 360, 0);
    if (!constant || !dac || !output || !graph.connect(constant->id, 0, dac->id, 0) ||
        !graph.connect(dac->id, 0, output->id, 0)) {
        return "could not build sample";
    }
    constant->setFloat("value", 0.25f);
    const int dacId = dac->id;
    std::string detail;
    auto loaded = persistSample(log, "28_dac_without_audio_dependency",
                                makeProject("DAC without Audio dependency",
                                            std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone(48000, 2, 0.1);
    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.audioTime = 0.5;
    ctx.time = 0.5;
    ctx.frame = 30;
    ctx.offline = true;
    if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
    logNodeProfile(log, loaded->graph);
    const Node *rendered = loaded->graph.find(dacId);
    const AudioBuffer *buffer =
        rendered && rendered->audioRenderOutput ? rendered->audioRenderOutput.get() : nullptr;
    log.line("frames=" + std::to_string(buffer ? buffer->frameCount : -1) +
             " start=" + std::to_string(buffer ? buffer->startFrame : -1) +
             " value=" + std::to_string(buffer && !buffer->samples.empty()
                                            ? buffer->samples.front()
                                            : 0.0f));
    if (!buffer || buffer->frameCount != 800 || buffer->startFrame != 24000 ||
        std::fabs(buffer->samples.front() - 0.25f) > 1.0e-6f) {
        return "synthesised DAC inherited hidden duration/state from project audio";
    }
    return {};
}

std::string runChainedAudioDomains(Renderer &renderer, SampleLog &log,
                                   const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *firstAdc = graph.addNode("dsp.adc", 100, 0);
    Node *firstDac = graph.addNode("dsp.dac", 200, 0);
    Node *dynamics = graph.addNode("dsp.dynamics", 300, 0);
    Node *secondAdc = graph.addNode("dsp.adc", 400, 0);
    Node *secondDac = graph.addNode("dsp.dac", 500, 0);
    Node *output = graph.addNode("out.audio", 600, 0);
    if (!source || !firstAdc || !firstDac || !dynamics || !secondAdc || !secondDac ||
        !output) {
        return "could not build sample";
    }
    dynamics->setBool("limiter", false);
    dynamics->setFloat("ratio", 1.0f);
    const int secondDacId = secondDac->id;
    bool wired = graph.connect(source->id, 0, firstAdc->id, 0);
    for (int channel = 0; channel < 2 && wired; ++channel) {
        wired = graph.connect(firstAdc->id, channel, firstDac->id, channel);
    }
    wired = wired && graph.connect(firstDac->id, 0, dynamics->id, 0) &&
            graph.connect(dynamics->id, 0, secondAdc->id, 0);
    for (int channel = 0; channel < 2 && wired; ++channel) {
        wired = graph.connect(secondAdc->id, channel, secondDac->id, channel);
    }
    wired = wired && graph.connect(secondDac->id, 0, output->id, 0);
    if (!wired) return "could not wire sample";
    std::string detail;
    auto loaded = persistSample(log, "29_chained_audio_domains",
                                makeProject("Chained audio domains", std::move(graph), audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone();
    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.audioTime = 0.25;
    ctx.time = 0.25;
    ctx.frame = 15;
    ctx.offline = true;
    if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
    logNodeProfile(log, loaded->graph);
    const Node *rendered = loaded->graph.find(secondDacId);
    const AudioBuffer *buffer =
        rendered && rendered->audioRenderOutput ? rendered->audioRenderOutput.get() : nullptr;
    const size_t sourceIndex = 12000u * static_cast<size_t>(audio->channels);
    const float expected = audio->samples[sourceIndex];
    log.line("regions=" + std::to_string(loaded->graph.lastAudioRateRegions) +
             " evaluated=" + std::to_string(loaded->graph.lastAudioRateRegionsEvaluated) +
             " first=" + std::to_string(buffer && !buffer->samples.empty()
                                            ? buffer->samples.front()
                                            : 0.0f) +
             " expected=" + std::to_string(expected));
    if (!buffer || buffer->frameCount != 800 || buffer->samples.empty() ||
        std::fabs(buffer->samples.front() - expected) > 1.0e-6f) {
        return "a frame-rate processor between ADC domains read stale audio";
    }
    if (loaded->graph.lastAudioRateRegionsEvaluated != 2) {
        return "chained independent ADC domains were not both evaluated";
    }
    return {};
}

Graph makeAudioBridge() {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *adc = graph.addNode("dsp.adc", 120, 0);
    Node *dac = graph.addNode("dsp.dac", 260, 0);
    Node *output = graph.addNode("out.audio", 400, 0);
    if (!source || !adc || !dac || !output || !graph.connect(source->id, 0, adc->id, 0) ||
        !graph.connect(adc->id, 0, dac->id, 0) ||
        !graph.connect(adc->id, 1, dac->id, 1) ||
        !graph.connect(dac->id, 0, output->id, 0)) {
        graph.clear();
    }
    return graph;
}

std::string runProcessedEndPadding(Renderer &renderer, SampleLog &log,
                                   const std::string &audioPath) {
    Project project =
        makeProject("Processed end padding", makeAudioBridge(), audioPath);
    project.video.useAudioDuration = false;
    project.video.duration = 0.2;
    project.audio.duration = 0.1;
    std::string detail;
    auto loaded = persistSample(log, "23_processed_end_padding", project, renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone(48000, 2, 0.1);
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    AudioPtr track;
    std::string error;
    if (!Exporter::renderOutputAudio(*loaded, audio, analysis, 0.0, 0.2, {}, {}, &track,
                                     &error)) {
        return error;
    }
    logNodeProfile(log, loaded->graph);
    log.line("frames=" + std::to_string(track ? track->frameCount : -1) +
             " start=" + std::to_string(track ? track->startFrame : -1));
    if (!track || track->frameCount != 9600 || track->channels != 2) {
        return "processed export truncated at the source EOF";
    }
    double head = 0.0;
    double tail = 0.0;
    for (long long frame = 0; frame < 4800; ++frame) {
        for (int channel = 0; channel < 2; ++channel) {
            const float sample =
                track->samples[static_cast<size_t>(frame) * 2 + channel];
            head += static_cast<double>(sample) * sample;
            const float padding = track->samples[static_cast<size_t>(frame + 4800) * 2 +
                                                 channel];
            tail += static_cast<double>(padding) * padding;
        }
    }
    log.line("head_energy=" + std::to_string(head) + " tail_energy=" + std::to_string(tail));
    if (head <= 1.0 || tail > 1.0e-8) {
        return "frames after EOF were not zero-filled at the correct positions";
    }
    return {};
}

std::string runFractionalWindow(Renderer &renderer, SampleLog &log,
                                const std::string &audioPath) {
    Project project =
        makeProject("Fractional export window", makeAudioBridge(), audioPath);
    project.video.fps = 29.97;
    project.video.trimStart = 0.04731;
    project.video.useAudioDuration = false;
    project.video.duration = 1.0;
    std::string detail;
    auto loaded = persistSample(log, "24_fractional_export_window", project, renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone(48000, 2, 1.0);
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    constexpr double start = 0.2137;
    constexpr double end = 0.3571;
    AudioPtr track;
    std::string error;
    if (!Exporter::renderOutputAudio(*loaded, audio, analysis, start, end, {}, {}, &track,
                                     &error)) {
        return error;
    }
    logNodeProfile(log, loaded->graph);
    const int frames = std::max(1, static_cast<int>(std::ceil((end - start) * 29.97)));
    const long long expectedStart =
        std::llround((loaded->video.trimStart + start) * 48000.0);
    const long long expectedEnd =
        std::llround((loaded->video.trimStart + start + frames / 29.97) * 48000.0);
    log.line("start_frame=" + std::to_string(track ? track->startFrame : -1) +
             " expected_start=" + std::to_string(expectedStart) +
             " frames=" + std::to_string(track ? track->frameCount : -1) +
             " expected_frames=" + std::to_string(expectedEnd - expectedStart));
    if (!track || track->startFrame != expectedStart ||
        track->frameCount != expectedEnd - expectedStart) {
        return "fractional export boundaries rounded inconsistently";
    }
    const size_t sourceIndex = static_cast<size_t>(expectedStart) * track->channels;
    const float expected = audio->samples[sourceIndex];
    log.line("first=" + std::to_string(track->samples.front()) +
             " source=" + std::to_string(expected));
    if (std::fabs(track->samples.front() - expected) > 1.0e-6f) {
        return "fractional export started at the wrong audio sample";
    }
    return {};
}

std::string runVideoPassReuse(Renderer &renderer, SampleLog &log,
                              const std::string &audioPath) {
    Project project =
        makeProject("Video pass reuses audio", makeAudioBridge(), audioPath);
    std::string detail;
    auto loaded = persistSample(log, "25_video_pass_audio_reuse", project, renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone();
    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.audioTime = 1000.0 / 48000.0;
    ctx.frame = 1;
    ctx.time = static_cast<double>(ctx.frame) / ctx.fps;
    ctx.offline = true;
    if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
    logNodeProfile(log, loaded->graph);
    const long long prePassSamples = loaded->graph.lastAudioRateSamples;
    for (Node &node : loaded->graph.nodes) node.resetSignalState();
    ctx.audioOutputAlreadyRendered = true;
    if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
    log.line("prepass_samples=" + std::to_string(prePassSamples) +
             " video_evaluated=" +
             std::to_string(loaded->graph.lastAudioRateRegionsEvaluated) +
             " video_samples=" + std::to_string(loaded->graph.lastAudioRateSamples));
    if (prePassSamples <= 0) return "the audio-only region did not render in the prepass";
    if (loaded->graph.lastAudioRateRegionsEvaluated != 0 ||
        loaded->graph.lastAudioRateSamples != 0) {
        return "video pass re-evaluated an audio-only ADC/DAC region";
    }
    return {};
}

std::string runTimelineWaveformDuration(Renderer &renderer, SampleLog &log,
                                        const std::string &audioPath) {
    Project project = makeProject("Timeline waveform duration", {}, audioPath);
    project.video.useAudioDuration = false;
    project.video.duration = 2.0;
    project.audio.duration = 5.0;
    std::string detail;
    auto loaded =
        persistSample(log, "47_timeline_waveform_duration", project, renderer, &detail);
    if (!loaded) return detail;
    constexpr double clipDuration = 5.0;
    constexpr int buckets = 100;

    const int start = loaded->audioOverviewBucketAt(0.0, clipDuration, buckets);
    const int quarter = loaded->audioOverviewBucketAt(0.5, clipDuration, buckets);
    const int middle = loaded->audioOverviewBucketAt(1.0, clipDuration, buckets);
    const int lastVisible = loaded->audioOverviewBucketAt(1.99, clipDuration, buckets);
    log.line("duration=2 start=" + std::to_string(start) +
             " quarter=" + std::to_string(quarter) + " middle=" + std::to_string(middle) +
             " last=" + std::to_string(lastVisible));
    if (start != 0 || quarter != 10 || middle != 20 || lastVisible != 39) {
        return "a shorter manual duration did not zoom into the audio overview";
    }

    loaded->video.duration = 10.0;
    const int endOfAudio = loaded->audioOverviewBucketAt(4.99, clipDuration, buckets);
    const int afterLong = loaded->audioOverviewBucketAt(5.0, clipDuration, buckets);
    const int silenceTail = loaded->audioOverviewBucketAt(9.99, clipDuration, buckets);
    log.line("duration=10 audio_end=" + std::to_string(endOfAudio) +
             " after=" + std::to_string(afterLong) +
             " tail=" + std::to_string(silenceTail));
    if (endOfAudio != 99 || afterLong != -1 || silenceTail != -1) {
        return "a longer manual duration did not zoom out into an opaque silence tail";
    }

    loaded->video.useAudioDuration = true;
    loaded->video.trimStart = 1.0;
    const int trimmedStart = loaded->audioOverviewBucketAt(0.0, clipDuration, buckets);
    const int trimmedEnd = loaded->audioOverviewBucketAt(3.99, clipDuration, buckets);
    log.line("trimmed_start=" + std::to_string(trimmedStart) +
             " trimmed_end=" + std::to_string(trimmedEnd));
    if (trimmedStart != 20 || trimmedEnd != 99) {
        return "trimming no longer maps the first timeline frame to the trimmed audio position";
    }
    return {};
}

std::string runNodeSpawnZoom(Renderer &renderer, SampleLog &log,
                             const std::string &audioPath) {
    Project project = makeProject("Node spawn zoom", {}, audioPath);
    project.view.panX = -1800.0f;
    project.view.panY = -920.0f;
    project.view.zoom = 2.5f;
    std::string detail;
    auto loaded = persistSample(log, "48_node_spawn_zoom", project, renderer, &detail);
    if (!loaded) return detail;

    const Rectangle viewport{100.0f, 60.0f, 900.0f, 650.0f};
    constexpr float nodeWidth = 192.0f;
    constexpr float nodeHeight = 140.0f;
    constexpr float margin = 10.0f;
    const Vector2 world =
        graphNodeSpawnPosition(viewport, loaded->view.panX, loaded->view.panY, loaded->view.zoom,
                               nodeWidth, nodeHeight, 11, margin);
    const float screenX = viewport.x + world.x * loaded->view.zoom + loaded->view.panX;
    const float screenY = viewport.y + world.y * loaded->view.zoom + loaded->view.panY;
    const float screenRight = screenX + nodeWidth * loaded->view.zoom;
    const float screenBottom = screenY + nodeHeight * loaded->view.zoom;
    log.line("zoom=" + std::to_string(loaded->view.zoom) +
             " screen_x=" + std::to_string(screenX) +
             " screen_y=" + std::to_string(screenY) +
             " screen_right=" + std::to_string(screenRight) +
             " screen_bottom=" + std::to_string(screenBottom));
    if (screenX < viewport.x + margin - 1.0e-3f ||
        screenY < viewport.y + margin - 1.0e-3f ||
        screenRight > viewport.x + viewport.width - margin + 1.0e-3f ||
        screenBottom > viewport.y + viewport.height - margin + 1.0e-3f) {
        return "zoomed canvas placement put the new block outside the visible border";
    }
    return {};
}

std::string runMediaMetadata(Renderer &renderer, SampleLog &log,
                             const std::string &audioPath) {
    Project project = makeProject("Media metadata", {}, "stale-track.ogg");
    project.audio.duration = 1.0;
    project.audio.sampleRate = 22050;
    project.audio.channels = 1;
    project.audio.codec = "vorbis";
    project.audio.transcodedAac = true;
    project.audio.transcodedRate = 48000;
    std::string detail;
    auto loaded = persistSample(log, "26_saved_media_metadata", project, renderer, &detail);
    if (!loaded) return detail;
    const std::string storedPath = loaded->audio.path;
    applyMediaProbe(loaded->audio, 12.5, 44100, 6, "flac", 900000, 123456);
    log.line("duration=" + std::to_string(loaded->audio.duration) +
             " rate=" + std::to_string(loaded->audio.sampleRate) +
             " channels=" + std::to_string(loaded->audio.channels) +
             " codec=" + loaded->audio.codec +
             " bytes=" + std::to_string(loaded->audio.fileSize));
    if (loaded->audio.path != storedPath || loaded->audio.duration != 12.5 ||
        loaded->audio.sampleRate != 44100 || loaded->audio.channels != 6 ||
        loaded->audio.codec != "flac" || loaded->audio.bitRate != 900000 ||
        loaded->audio.fileSize != 123456) {
        return "saved media metadata was not refreshed from the current file";
    }
    if (!loaded->audio.transcodedAac || loaded->audio.transcodedRate != 48000) {
        return "metadata refresh discarded the export conversion intent";
    }
    return {};
}

std::string runPreviewClock(Renderer &renderer, SampleLog &log,
                            const std::string &audioPath) {
    Project project = makeProject("Preview clock", {}, audioPath);
    project.video.trimStart = 0.4375;
    std::string detail;
    auto loaded = persistSample(log, "27_direct_preview_clock", project, renderer, &detail);
    if (!loaded) return detail;
    const double clipPosition = 9.8125;
    const double playhead = loaded->playheadForClipPosition(clipPosition);
    log.line("clip_position=" + std::to_string(clipPosition) +
             " trim_start=" + std::to_string(loaded->video.trimStart) +
             " playhead=" + std::to_string(playhead));
    if (std::fabs(playhead - 9.375) > 1.0e-9) {
        return "direct preview did not derive the playhead from the audio clock";
    }
    return {};
}

std::string runImportRollback(Renderer &renderer, SampleLog &log,
                              const std::string &audioPath) {
    Project project = makeProject("Import rollback", {}, "current.wav");
    project.audio.duration = 3.0;
    project.audio.sampleRate = 44100;
    project.audio.channels = 2;
    project.audio.codec = "pcm_s16le";
    std::string detail;
    auto loaded = persistSample(log, "30_failed_import_rollback", project, renderer, &detail);
    if (!loaded) return detail;
    const MediaRef before = loaded->audio;
    MediaRef staged;
    staged.path = "candidate.wav";
    staged.codec = "pcm_s16le";
    staged.fileSize = 4096;
    AudioBuffer failed;
    const bool installed = applyImportedMedia(*loaded, staged, failed);
    log.line("invalid_install=" + std::to_string(installed ? 1 : 0) +
             " path=" + loaded->audio.path +
             " duration=" + std::to_string(loaded->audio.duration));
    if (installed || loaded->audio.path != before.path ||
        loaded->audio.duration != before.duration ||
        loaded->audio.sampleRate != before.sampleRate ||
        loaded->audio.channels != before.channels ||
        loaded->audio.codec != before.codec) {
        return "a failed decode replaced the current project media";
    }
    AudioBuffer decoded;
    decoded.channels = 2;
    decoded.sampleRate = 48000;
    decoded.frameCount = 48000;
    decoded.samples.assign(96000, 0.0f);
    if (!applyImportedMedia(*loaded, staged, decoded)) {
        return "a valid decoded replacement was not installed";
    }
    log.line("valid_path=" + loaded->audio.path +
             " duration=" + std::to_string(loaded->audio.duration) +
             " bytes=" + std::to_string(loaded->audio.fileSize));
    if (loaded->audio.path != staged.path || loaded->audio.duration != 1.0 ||
        loaded->audio.sampleRate != 48000 || loaded->audio.channels != 2 ||
        loaded->audio.fileSize != staged.fileSize) {
        return "a successful replacement did not refresh project media";
    }
    return {};
}

std::string runAnalysisAfterEnd(Renderer &renderer, SampleLog &log,
                                const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *analyzer = graph.addNode("dsp.analyze", 180, 0);
    if (!source || !analyzer || !graph.connect(source->id, 0, analyzer->id, 0)) {
        return "could not build sample";
    }
    const int analyzerId = analyzer->id;
    std::string detail;
    auto loaded = persistSample(log, "31_analysis_after_audio_end",
                                makeProject("Analysis after audio end", std::move(graph),
                                            audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const auto audio = makeTone(48000, 2, 0.1);
    const auto analysis = analyzeAudio(*audio, AnalysisSettings{}, {}, audio);
    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.analysis = analysis;
    ctx.audioTime = 0.05;
    ctx.time = 0.05;
    ctx.frame = 3;
    if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
    const Node *node = loaded->graph.find(analyzerId);
    const float inside = node && node->outputs.size() > 1 ? node->outputs[1].scalar : 0.0f;
    ctx.audioTime = 0.5;
    ctx.time = 0.5;
    ctx.frame = 30;
    if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
    node = loaded->graph.find(analyzerId);
    const float after = node && node->outputs.size() > 1 ? node->outputs[1].scalar : -1.0f;
    log.line("inside_level=" + std::to_string(inside) +
             " after_level=" + std::to_string(after) +
             " analysis_duration=" + std::to_string(analysis->duration));
    logNodeProfile(log, loaded->graph);
    if (inside <= 0.0f) return "the in-range analysis probe measured silence";
    if (after != 0.0f) return "analysis clamped to the final frame after audio EOF";
    return {};
}

std::string runChannelMatrix(Renderer &renderer, SampleLog &log,
                             const std::string &audioPath) {
    Project persisted = makeProject("Channel matrix", {}, audioPath);
    persisted.audio.channels = 8;
    std::string detail;
    auto loaded = persistSample(log, "17_channel_matrix", persisted, renderer, &detail);
    if (!loaded) return detail;
    const int channelsToTest[] = {1, 2, 6, 8};
    for (int channels : channelsToTest) {
        Graph graph;
        Node *source = graph.addNode("src.audio", 0, 0);
        Node *adc = graph.addNode("dsp.adc", 120, 0);
        Node *dac = graph.addNode("dsp.dac", 260, 0);
        Node *output = graph.addNode("out.audio", 400, 0);
        if (!source || !adc || !dac || !output) return "could not build channel sample";
        adc->setInt("channels", channels);
        dac->setInt("channels", channels);
        Registry::applyChannelPorts(*adc);
        Registry::applyChannelPorts(*dac);
        bool wired = graph.connect(source->id, 0, adc->id, 0);
        for (int channel = 0; channel < channels && wired; ++channel) {
            wired = graph.connect(adc->id, channel, dac->id, channel);
        }
        wired = wired && graph.connect(dac->id, 0, output->id, 0);
        if (!wired) return "could not wire channel sample";
        const auto audio = makeTone(48000, channels, 0.1);
        EvalContext ctx;
        ctx.fps = 60.0f;
        ctx.duration = 1.0;
        ctx.audio = audio;
        ctx.audioTime = 0.05;
        ctx.time = 0.05;
        ctx.frame = 3;
        ctx.offline = true;
        if (!graph.evaluate(ctx)) return graph.lastError;
        logNodeProfile(log, graph);
        const Node *renderedDac = graph.find(dac->id);
        const AudioBuffer *buffer =
            renderedDac && renderedDac->audioRenderOutput
                ? renderedDac->audioRenderOutput.get()
                : nullptr;
        log.line("channels=" + std::to_string(channels) + " output_channels=" +
                 std::to_string(buffer ? buffer->channels : -1) +
                 " frames=" + std::to_string(buffer ? buffer->frameCount : -1));
        if (!buffer || buffer->channels != channels || buffer->frameCount != 800) {
            return "an ADC/DAC bridge lost its channel layout";
        }
        const size_t base = static_cast<size_t>(400) * static_cast<size_t>(channels);
        for (int channel = 0; channel < channels; ++channel) {
            if (std::fabs(buffer->samples[base + static_cast<size_t>(channel)] -
                          audio->samples[base + static_cast<size_t>(channel)]) > 1.0e-6f) {
                return "an ADC/DAC bridge crossed channel samples";
            }
        }
    }
    return {};
}

std::string runRateMatrix(Renderer &renderer, SampleLog &log, const std::string &audioPath) {
    Graph graph;
    Node *source = graph.addNode("src.audio", 0, 0);
    Node *adc = graph.addNode("dsp.adc", 100, 0);
    Node *dac = graph.addNode("dsp.dac", 220, 0);
    Node *output = graph.addNode("out.audio", 360, 0);
    if (!source || !adc || !dac || !output || !graph.connect(source->id, 0, adc->id, 0) ||
        !graph.connect(adc->id, 0, dac->id, 0) ||
        !graph.connect(adc->id, 1, dac->id, 1) || !graph.connect(dac->id, 0, output->id, 0)) {
        return "could not build sample";
    }
    const int dacId = dac->id;
    std::string detail;
    auto loaded = persistSample(log, "18_sample_rate_frame_rate_matrix",
                                makeProject("Sample rate and frame rate matrix", std::move(graph),
                                            audioPath),
                                renderer, &detail);
    if (!loaded) return detail;
    const int rates[] = {8000, 44100, 48000, 96000, 192000};
    const double ratesFps[] = {23.976, 24.0, 29.97, 30.0, 59.94, 120.0};
    for (int rate : rates) {
        const auto audio = makeTone(rate, 2, 1.0);
        for (double fps : ratesFps) {
            for (Node &node : loaded->graph.nodes) node.resetSignalState();
            EvalContext ctx;
            ctx.fps = static_cast<float>(fps);
            ctx.duration = 1.0;
            ctx.audio = audio;
            ctx.audioTime = 0.1;
            ctx.time = 0.1;
            ctx.frame = static_cast<int>(std::llround(0.1 * fps));
            ctx.offline = true;
            if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
            const Node *node = loaded->graph.find(dacId);
            const long long expected =
                std::llround((0.1 + 1.0 / fps) * rate) - std::llround(0.1 * rate);
            log.line("rate=" + std::to_string(rate) + " fps=" + std::to_string(fps) +
                     " frames=" +
                     std::to_string(node && node->audioRenderOutput
                                        ? node->audioRenderOutput->frameCount
                                        : -1) +
                     " expected=" + std::to_string(expected));
            if (!node || !node->audioRenderOutput ||
                node->audioRenderOutput->frameCount != expected) {
                return "unity bridge failed a sample-rate/frame-rate combination";
            }
        }
    }
    logNodeProfile(log, loaded->graph);
    return {};
}

std::string runAutomationEasing(Renderer &renderer, SampleLog &log,
                                const std::string &audioPath) {
    Graph graph;
    Node *automation = graph.addNode("mod.automation", 0, 0);
    if (!automation) return "could not build the Automation block";
    const int automationId = automation->id;
    Param *curve = automation->find("curve");
    if (!curve) return "the Automation block has no curve";
    curve->keys = {
        Keyframe{0.0, 0.0f, 0},
        Keyframe{0.30, 0.22f, curveEasingId(CurveEasingFamily::Sine, CurveEasingMode::Out)},
        Keyframe{0.62, 0.78f,
                 curveEasingId(CurveEasingFamily::Spring, CurveEasingMode::InOut)},
        Keyframe{1.0, 1.0f,
                 curveEasingId(CurveEasingFamily::Exponential, CurveEasingMode::In)},
    };
    automation->setBool("bipolar", true);
    Project project = makeProject("Automation easing round trip", std::move(graph), audioPath);
    project.view.selectedNode = automationId;
    std::string detail;
    auto loaded = persistSample(log, "36_automation_easing_roundtrip", project, renderer,
                                &detail);
    if (!loaded) return detail;
    Node *loadedNode = loaded->graph.find(automationId);
    Param *loadedCurve = loadedNode ? loadedNode->find("curve") : nullptr;
    if (!loadedCurve || loadedCurve->keys.size() != 4) {
        return "the curve keys did not survive project round trip";
    }

    const CurveEasingFamily families[] = {
        CurveEasingFamily::Linear,      CurveEasingFamily::Quadratic,
        CurveEasingFamily::Cubic,       CurveEasingFamily::Sine,
        CurveEasingFamily::Exponential, CurveEasingFamily::Spring,
        CurveEasingFamily::Step,
    };
    for (CurveEasingFamily family : families) {
        for (int modeIndex = 0; modeIndex < 3; ++modeIndex) {
            const CurveEasingMode mode = static_cast<CurveEasingMode>(modeIndex);
            const int easing = curveEasingId(family, mode);
            if (curveEasingFamily(easing) != family) {
                return std::string("easing family did not round trip for ") +
                       curveEasingFamilyName(family);
            }
            if (family != CurveEasingFamily::Linear &&
                family != CurveEasingFamily::Step &&
                curveEasingMode(easing) != mode) {
                return std::string("easing mode did not round trip for ") +
                       curveEasingFamilyName(family);
            }
            Param probe = makeCurveParam("curve", "Curve");
            probe.keys = {Keyframe{0.0, 0.0f, 0}, Keyframe{1.0, 1.0f, easing}};
            for (int sample = 0; sample <= 32; ++sample) {
                const float value = probe.evalCurve(static_cast<double>(sample) / 32.0);
                if (!std::isfinite(value) || value < -1.0e-5f || value > 1.0f + 1.0e-5f) {
                    return std::string("easing escaped the normalized range for ") +
                           curveEasingFamilyName(family);
                }
            }
        }
    }
    const auto expectedSpring =
        curveEasingId(CurveEasingFamily::Spring, CurveEasingMode::InOut);
    Param searchCurve = makeCurveParam("curve", "Curve");
    searchCurve.keys = {Keyframe{0.0, 0.0f, 0}, Keyframe{0.25, 0.2f, 0},
                        Keyframe{0.7, 0.9f, 0}, Keyframe{1.0, 1.0f, 0}};
    const float searched = searchCurve.evalCurve(0.5);
    const float expectedSearched = 0.2f + (0.5f - 0.25f) / (0.7f - 0.25f) * (0.9f - 0.2f);
    log.line("keys=" + std::to_string(loadedCurve->keys.size()) + " spring=" +
             std::to_string(loadedCurve->keys[2].easing) + " expected_spring=" +
             std::to_string(expectedSpring));
    log.line("binary_segment_value=" + std::to_string(searched) + " expected=" +
             std::to_string(expectedSearched));
    log.line("value_0=" + std::to_string(loadedCurve->evalCurve(0.0)) +
             " value_50=" + std::to_string(loadedCurve->evalCurve(0.5)) +
             " value_100=" + std::to_string(loadedCurve->evalCurve(1.0)));
    if (loadedCurve->keys[2].easing != expectedSpring) {
        return "the Spring INOUT easing id changed during save/load";
    }
    if (std::fabs(loadedCurve->evalCurve(0.0)) > 1.0e-6f ||
        std::fabs(loadedCurve->evalCurve(1.0) - 1.0f) > 1.0e-6f) {
        return "easing did not preserve the curve endpoints";
    }
    if (std::fabs(searched - expectedSearched) > 1.0e-6f) {
        return "the binary curve search selected the wrong segment";
    }
    return {};
}

std::string runAutomationLoopPhase(Renderer &renderer, SampleLog &log,
                                   const std::string &audioPath) {
    Graph graph;
    Node *automation = graph.addNode("mod.automation", 0, 0);
    if (!automation) return "could not build the Automation block";
    const int automationId = automation->id;
    if (Param *curve = automation->find("curve")) {
        curve->keys = {Keyframe{0.0, 0.0f, 0}, Keyframe{1.0, 1.0f, 0}};
    } else {
        return "the Automation block has no curve";
    }
    automation->setBool("slice", false);
    automation->setBool("loop", true);
    automation->setBool("smooth", false);
    automation->setFloat("loopLength", 0.25f);
    Project project = makeProject("Automation loop phase", std::move(graph), audioPath);
    project.view.selectedNode = automationId;
    std::string detail;
    auto loaded = persistSample(log, "37_automation_loop_phase", project, renderer, &detail);
    if (!loaded) return detail;
    Node *loadedNode = loaded->graph.find(automationId);
    if (!loadedNode) return "the Automation block disappeared";

    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 8.0;
    ctx.time = 3.4;
    ctx.frame = 204;
    ctx.offline = true;
    if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
    const float value = loadedNode->outputs.empty() ? -1.0f : loadedNode->outputs[0].scalar;
    const auto position = loadedNode->runtimeState.find("pos");
    const double published = position == loadedNode->runtimeState.end() ? -1.0 : position->second;
    log.line("time=3.4 duration=8 loop=0.25 value=" + std::to_string(value) +
             " published_position=" + std::to_string(published));
    if (std::fabs(published - 0.7) > 1.0e-5 || std::fabs(value - 0.7f) > 1.0e-5f) {
        return "Loop did not publish the phase used by the Inspector playhead";
    }
    return {};
}

std::string runCurveNormalization(Renderer &renderer, SampleLog &log,
                                  const std::string &audioPath) {
    Graph graph;
    Node *automation = graph.addNode("mod.automation", 0, 0);
    if (!automation) return "could not build the Automation block";
    const int automationId = automation->id;
    Param *curve = automation->find("curve");
    if (!curve) return "the Automation block has no curve";
    curve->keys = {
        Keyframe{0.80, 1.4f, 99},
        Keyframe{0.20, -0.5f, 5},
        Keyframe{-0.5, 0.25f, 3},
        Keyframe{1.5, 0.60f, 17},
    };
    Project project = makeProject("Automation curve normalization", std::move(graph), audioPath);
    project.view.selectedNode = automationId;
    std::string detail;
    auto loaded = persistSample(log, "38_automation_curve_normalization", project, renderer,
                                &detail);
    if (!loaded) return detail;
    Node *loadedNode = loaded->graph.find(automationId);
    Param *loadedCurve = loadedNode ? loadedNode->find("curve") : nullptr;
    if (!loadedCurve || loadedCurve->keys.size() != 4) {
        return "the hand-edited keys did not load";
    }
    std::string times, values, easings;
    for (const Keyframe &key : loadedCurve->keys) {
        times += std::to_string(key.time) + ",";
        values += std::to_string(key.value) + ",";
        easings += std::to_string(key.easing) + ",";
    }
    log.line("times=" + times + " values=" + values + " easings=" + easings);
    const double expectedTimes[] = {0.0, 0.2, 0.8, 1.0};
    const float expectedValues[] = {0.25f, 0.0f, 1.0f, 0.6f};
    const int expectedEasings[] = {3, 5, 0, 0};
    for (size_t i = 0; i < loadedCurve->keys.size(); ++i) {
        if (std::fabs(loadedCurve->keys[i].time - expectedTimes[i]) > 1.0e-9 ||
            std::fabs(loadedCurve->keys[i].value - expectedValues[i]) > 1.0e-6f ||
            loadedCurve->keys[i].easing != expectedEasings[i]) {
            return "curve normalization did not sort/clamp/validate a key";
        }
    }
    return {};
}

std::string runTriggerAliasEdge(Renderer &renderer, SampleLog &log,
                                const std::string &audioPath) {
    if (!portTypeCompatible(PortType::Scalar, PortType::Trigger) ||
        !portTypeCompatible(PortType::Trigger, PortType::Scalar)) {
        return "Trigger is not Scalar-compatible in both directions";
    }
    const Value aliased = convertValue(Value::makeScalar(2.5f), PortType::Trigger);
    if (!isScalarLikePort(aliased.type) || std::fabs(aliased.scalar - 2.5f) > 1.0e-6f) {
        return "Scalar -> Trigger conversion changed the payload";
    }

    Graph graph;
    Node *source = graph.addNode("math.constant", 0, 0);
    Node *counter = graph.addNode("mod.counter", 180, 0);
    if (!source || !counter) return "could not build the Trigger sample";
    if (!graph.connect(source->id, 0, counter->id, 0)) {
        return graph.lastError.empty() ? "Scalar could not feed Trigger" : graph.lastError;
    }
    counter->setInt("modulus", 3);
    const int sourceId = source->id;
    const int counterId = counter->id;
    Project project = makeProject("Trigger alias and edge", std::move(graph), audioPath);
    project.view.selectedNode = counterId;
    std::string detail;
    auto loaded = persistSample(log, "39_trigger_alias_edge", std::move(project),
                                renderer, &detail);
    if (!loaded) return detail;
    Node *loadedSource = loaded->graph.find(sourceId);
    Node *loadedCounter = loaded->graph.find(counterId);
    if (!loadedSource || !loadedCounter) return "the Trigger sample lost a block";

    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    int frame = 0;
    const auto evaluate = [&](float trigger) {
        loadedSource->setFloat("value", trigger);
        ctx.frame = frame++;
        ctx.time = static_cast<double>(ctx.frame) / ctx.fps;
        if (!loaded->graph.evaluate(ctx)) return -999;
        return loadedCounter->counterValue;
    };
    const float inputs[] = {-2.0f, 2.0f, 5.0f, 0.5f, 1.0f, 1.0f, 0.0f, 0.999f, 1.0f};
    const int expected[] = {0, 1, 1, 1, 2, 2, 2, 2, 0};
    for (int i = 0; i < 9; ++i) {
        const int actual = evaluate(inputs[i]);
        log.line("step=" + std::to_string(i) + " input=" + std::to_string(inputs[i]) +
                 " counter=" + std::to_string(actual) + " expected=" +
                 std::to_string(expected[i]));
        if (actual != expected[i]) {
            return "a Trigger action ran off its rising edge or lost Scalar mixing";
        }
    }
    loadedCounter->resetSignalState();
    const int resetValue = evaluate(1.0f);
    log.line("after_reset_input=1 counter=" + std::to_string(resetValue));
    if (resetValue != 1) return "Trigger history did not reset to its initial state";
    return {};
}

std::string runRingbufferTriggers(Renderer &renderer, SampleLog &log,
                                  const std::string &audioPath) {
    Graph graph;
    Node *input = graph.addNode("math.constant", 0, 0);
    Node *clean = graph.addNode("math.constant", 0, 80);
    Node *reset = graph.addNode("math.constant", 0, 160);
    Node *ring = graph.addNode("mod.ringbuffer", 220, 0);
    if (!input || !clean || !reset || !ring ||
        !graph.connect(input->id, 0, ring->id, 0) ||
        !graph.connect(clean->id, 0, ring->id, 3) ||
        !graph.connect(reset->id, 0, ring->id, 4)) {
        return "could not build the Ringbuffer Trigger sample";
    }
    ring->setInt("size", 4);
    ring->setFloat("speed", 1.0f);
    input->setFloat("value", 0.0f);
    clean->setFloat("value", 0.0f);
    reset->setFloat("value", 0.0f);
    const int inputId = input->id;
    const int cleanId = clean->id;
    const int resetId = reset->id;
    const int ringId = ring->id;
    std::string detail;
    auto loaded = persistSample(
        log, "40_ringbuffer_triggers",
        makeProject("Ringbuffer Trigger actions", std::move(graph), audioPath), renderer, &detail);
    if (!loaded) return detail;
    Node *loadedInput = loaded->graph.find(inputId);
    Node *loadedClean = loaded->graph.find(cleanId);
    Node *loadedReset = loaded->graph.find(resetId);
    Node *loadedRing = loaded->graph.find(ringId);
    if (!loadedInput || !loadedClean || !loadedReset || !loadedRing) {
        return "the Ringbuffer Trigger sample lost a block";
    }

    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    int frame = 0;
    const auto evaluate = [&]() {
        ctx.frame = frame++;
        ctx.time = static_cast<double>(ctx.frame) / ctx.fps;
        return loaded->graph.evaluate(ctx);
    };
    loadedInput->setFloat("value", 0.5f);
    for (int i = 0; i < 8; ++i) {
        if (!evaluate()) return loaded->graph.lastError;
    }
    const float filledAverage = loadedRing->outputs[1].scalar;
    loadedInput->setFloat("value", 0.0f);
    loadedClean->setFloat("value", 1.0f);
    if (!evaluate()) return loaded->graph.lastError;
    double remaining = 0.0;
    for (float sample : loadedRing->ringValues) remaining += std::fabs(sample);
    log.line("filled_average=" + std::to_string(filledAverage) +
             " clean_sum=" + std::to_string(remaining) +
             " clean_count=" + std::to_string(loadedRing->ringCount));
    if (std::fabs(filledAverage - 0.5f) > 1.0e-5f || remaining > 1.0e-7 ||
        loadedRing->ringCount != 1 || std::fabs(loadedRing->ringSum) > 1.0e-7) {
        return "Ringbuffer Clean did not zero and restart the stored signal";
    }

    loadedClean->setFloat("value", 0.0f);
    loadedInput->setFloat("value", 0.5f);
    for (int i = 0; i < 5; ++i) {
        if (!evaluate()) return loaded->graph.lastError;
    }
    loadedReset->setFloat("value", 1.0f);
    if (!evaluate()) return loaded->graph.lastError;
    const double phaseAfterReset = loadedRing->ringPhase;
    const auto published = loadedRing->runtimeState.find("phase");
    const double displayedPhase =
        published == loadedRing->runtimeState.end() ? -1.0 : published->second;
    if (!evaluate()) return loaded->graph.lastError;
    const double phaseAfterHeldTrigger = loadedRing->ringPhase;
    log.line("reset_phase=" + std::to_string(phaseAfterReset) +
             " displayed=" + std::to_string(displayedPhase) +
             " held_trigger_phase=" + std::to_string(phaseAfterHeldTrigger) +
             " inspector_phase=" + std::to_string(loadedRing->pfloat("phase", 0.0f)));
    if (phaseAfterReset > 1.0 / 60.0 + 1.0e-6 || displayedPhase > 1.0e-6 ||
        std::fabs(phaseAfterHeldTrigger - 2.0 / 60.0) > 1.0e-6 ||
        std::fabs(loadedRing->pfloat("phase", 0.0f)) > 1.0e-7) {
        return "Ringbuffer Reset Phase changed arguments or did not use a rising edge";
    }
    return {};
}

std::string runModuloCounterState(Renderer &renderer, SampleLog &log,
                                  const std::string &audioPath) {
    Graph graph;
    Node *trigger = graph.addNode("math.constant", 0, 0);
    Node *counter = graph.addNode("mod.counter", 200, 0);
    if (!trigger || !counter || !graph.connect(trigger->id, 0, counter->id, 0)) {
        return "could not build the Modulo Counter sample";
    }
    trigger->setFloat("value", 0.0f);
    counter->setInt("modulus", 4);
    const int triggerId = trigger->id;
    const int counterId = counter->id;
    Project project = makeProject("Modulo Counter state", std::move(graph), audioPath);
    project.view.selectedNode = counterId;
    std::string detail;
    auto loaded = persistSample(log, "43_modulo_counter_state", std::move(project), renderer,
                                &detail);
    if (!loaded) return detail;
    Node *loadedTrigger = loaded->graph.find(triggerId);
    Node *loadedCounter = loaded->graph.find(counterId);
    if (!loadedTrigger || !loadedCounter) return "the Modulo Counter sample lost a block";

    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    int frame = 0;
    const auto evaluate = [&](float input) {
        loadedTrigger->setFloat("value", input);
        ctx.frame = frame++;
        ctx.time = static_cast<double>(ctx.frame) / ctx.fps;
        if (!loaded->graph.evaluate(ctx)) return -999;
        return loadedCounter->counterValue;
    };
    const int expected[] = {0, 1, 1, 1, 2, 2, 3, 3, 0};
    const float inputs[] = {0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f,
                            1.0f, 0.0f, 1.0f};
    for (int i = 0; i < 9; ++i) {
        const int actual = evaluate(inputs[i]);
        log.line("step=" + std::to_string(i) + " counter=" + std::to_string(actual) +
                 " expected=" + std::to_string(expected[i]));
        if (actual != expected[i]) return "Modulo Counter did not wrap at its modulus";
    }
    loadedCounter->counterValue = 9;
    loadedCounter->counterModulus = 4;
    loadedCounter->setInt("modulus", 3);
    const int normalized = evaluate(0.0f);
    log.line("modulus_change_value=" + std::to_string(normalized) + " expected=0");
    if (normalized != 0) return "changing Modulus did not normalize the retained integer";
    loadedCounter->resetSignalState();
    const int firstAfterReset = evaluate(1.0f);
    const float output = loadedCounter->outputs[0].scalar;
    log.line("after_reset_counter=" + std::to_string(firstAfterReset) +
             " output=" + std::to_string(output));
    if (firstAfterReset != 1 || std::fabs(output - 1.0f) > 1.0e-6f) {
        return "Modulo Counter did not return to its clean initial state";
    }
    return {};
}

std::string runAmountVcaSemantics(Renderer &renderer, SampleLog &log,
                                  const std::string &audioPath) {
    Graph graph;
    Node *input = graph.addNode("math.constant", 0, 0);
    Node *amount = graph.addNode("mod.amount", 220, 0);
    if (!input || !amount || !graph.connect(input->id, 0, amount->id, 0)) {
        return "could not build the Amount / VCA sample";
    }
    input->setFloat("value", 0.0f);
    const int inputId = input->id;
    const int amountId = amount->id;
    Project project = makeProject("Amount VCA semantics", std::move(graph), audioPath);
    project.view.selectedNode = amountId;
    std::string detail;
    auto loaded = persistSample(log, "44_amount_vca_semantics", std::move(project), renderer,
                                &detail);
    if (!loaded) return detail;
    Node *loadedInput = loaded->graph.find(inputId);
    Node *loadedAmount = loaded->graph.find(amountId);
    if (!loadedInput || !loadedAmount) return "the Amount / VCA sample lost a block";

    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    int frame = 0;
    const auto evaluate = [&](float dry) {
        loadedInput->setFloat("value", dry);
        ctx.frame = frame++;
        ctx.time = static_cast<double>(ctx.frame) / ctx.fps;
        if (!loaded->graph.evaluate(ctx)) return -999.0f;
        return loadedAmount->outputs[0].scalar;
    };
    const auto reset = [&]() {
        loadedAmount->setFloat("amount", 1.0f);
        loadedAmount->setFloat("gain", 0.0f);
        loadedAmount->setFloat("offset", 0.0f);
        loadedAmount->setFloat("curve", 0.0f);
        loadedAmount->setInt("quantize", 0);
    };

    reset();
    loadedAmount->setFloat("amount", 0.0f);
    loadedAmount->setFloat("gain", 36.0f);
    const float dryOnly = evaluate(0.4f);
    if (std::fabs(dryOnly - 0.4f) > 1.0e-6f) {
        return "Amount did not blend fully to the dry signal";
    }

    reset();
    loadedAmount->setFloat("gain", -6.0f);
    const float minusSixDb = evaluate(1.0f);
    const float expectedMinusSix = std::pow(10.0f, -6.0f / 20.0f);
    const auto publishedGain = loadedAmount->runtimeState.find("value.gain");
    const float publishedGainDb =
        publishedGain == loadedAmount->runtimeState.end() ? 999.0f
                                                          : static_cast<float>(publishedGain->second);
    log.line("dry_only=" + std::to_string(dryOnly) + " minus6db=" +
             std::to_string(minusSixDb) + " published_gain_db=" +
             std::to_string(publishedGainDb));
    if (std::fabs(minusSixDb - expectedMinusSix) > 1.0e-5f ||
        std::fabs(publishedGainDb + 6.0f) > 1.0e-5f) {
        return "Gain does not apply the requested dB value";
    }

    reset();
    loadedAmount->setFloat("gain", -96.0f);
    const float muted = evaluate(0.7f);
    loadedAmount->setFloat("gain", 36.0f);
    const float boosted = evaluate(0.1f);
    if (std::fabs(muted) > 1.0e-7f ||
        std::fabs(boosted - 0.1f * std::pow(10.0f, 36.0f / 20.0f)) > 1.0e-4f) {
        return "Gain range does not mute at -inf or reach +36 dB";
    }

    reset();
    const float linearShape = evaluate(0.125f);
    loadedAmount->setFloat("curve", 1.0f);
    const float cubeRootShape = evaluate(0.125f);
    loadedAmount->setFloat("curve", 0.5f);
    const float halfShape = evaluate(0.125f);
    const float expectedHalf = lerp(0.125f, std::cbrt(0.125f), 0.5f);
    log.line("shape_linear=" + std::to_string(linearShape) + " shape_cbrt=" +
             std::to_string(cubeRootShape) + " shape_half=" + std::to_string(halfShape));
    if (std::fabs(linearShape - 0.125f) > 1.0e-6f ||
        std::fabs(cubeRootShape - 0.5f) > 1.0e-6f ||
        std::fabs(halfShape - expectedHalf) > 1.0e-6f) {
        return "Cube-root blend did not interpolate the shaper";
    }

    reset();
    loadedAmount->setInt("quantize", 1);
    const float quantizedInputs[] = {-2.0f, -0.51f, -0.49f, 0.49f, 0.51f, 2.0f};
    const float quantizedExpected[] = {-1.0f, -1.0f, 0.0f, 0.0f, 1.0f, 1.0f};
    for (int i = 0; i < 6; ++i) {
        const float actual = evaluate(quantizedInputs[i]);
        log.line("quantize1_input=" + std::to_string(quantizedInputs[i]) + " output=" +
                 std::to_string(actual));
        if (std::fabs(actual - quantizedExpected[i]) > 1.0e-6f) {
            return "Quantize step 1 did not produce {-1, 0, 1}";
        }
    }
    const float mixedQuantized = [&]() {
        loadedAmount->setFloat("amount", 0.5f);
        return evaluate(0.51f);
    }();
    if (std::fabs(mixedQuantized - 0.755f) > 1.0e-6f) {
        return "Amount did not crossfade dry with the quantized wet path";
    }

    Graph portGraph;
    Node *portInput = portGraph.addNode("math.constant", 0, 0);
    Node *portAmount = portGraph.addNode("math.constant", 0, 80);
    Node *portGain = portGraph.addNode("math.constant", 0, 160);
    Node *portOffset = portGraph.addNode("math.constant", 0, 240);
    Node *portVca = portGraph.addNode("mod.amount", 220, 0);
    if (!portInput || !portAmount || !portGain || !portOffset || !portVca ||
        !portGraph.connect(portInput->id, 0, portVca->id, 0) ||
        !portGraph.connect(portAmount->id, 0, portVca->id, 1) ||
        !portGraph.connect(portGain->id, 0, portVca->id, 2) ||
        !portGraph.connect(portOffset->id, 0, portVca->id, 3)) {
        return "could not build the Amount / VCA port sample";
    }
    portInput->setFloat("value", 1.0f);
    portAmount->setFloat("value", 0.25f);
    portGain->setFloat("value", 1.0f);
    portOffset->setFloat("value", 0.0f);
    portVca->setFloat("gain", 0.0f);
    portVca->setFloat("curve", 0.0f);
    portVca->setInt("quantize", 0);
    ctx.frame = 0;
    ctx.time = 0.0;
    if (!portGraph.evaluate(ctx)) return portGraph.lastError;
    const float portResult = portVca->outputs[0].scalar;
    const float portWet = std::pow(10.0f, 24.0f / 20.0f);
    const float expectedPort = 1.0f + (portWet - 1.0f) * 0.25f;
    log.line("port_amount=" + std::to_string(portAmount->pfloat("value", 0.0f)) +
             " port_gain_db=24 result=" + std::to_string(portResult));
    if (std::fabs(portResult - expectedPort) > 1.0e-5f) {
        return "connected Amount or Gain did not use the dry/wet dB semantics";
    }
    return {};
}

std::string runAmountVcaMigration(Renderer &renderer, SampleLog &log,
                                  const std::string &audioPath) {
    (void)audioPath;
    const std::filesystem::path path =
        std::filesystem::path(PF_TEST_OUTPUT_DIR) / "projects" /
        "45_amount_vca_migration.pforge";
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) return "could not create the legacy Amount / VCA project directory";
    const std::string legacy = R"({
  "application": "PulseForge",
  "version": 1,
  "name": "Legacy Amount VCA",
  "video": {"width": 128, "height": 96, "fps": 60, "useAudioDuration": false, "duration": 1},
  "output": {"container": "mp4", "videoCodec": "libx264", "audioCodec": "aac", "audioSampleRate": 48000},
  "media": {"path": ""},
  "view": {"selectedNode": 1},
  "blocks": [{
    "id": 1,
    "kind": "mod.amount",
    "title": "Legacy VCA",
    "x": 0,
    "y": 0,
    "enabled": true,
    "params": {"amount": 2, "gain": 1, "offset": 0, "curve": 2, "quantize": 1}
  }],
  "connections": []
})";
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return "could not write the legacy Amount / VCA project";
    file << legacy;
    file.close();
    log.line("project=" + path.string());

    Project loaded;
    std::string loadError;
    if (!loaded.load(path.string(), &loadError, &renderer.shaders())) {
        return "legacy Amount / VCA load failed: " + loadError;
    }
    const Node *block = loaded.graph.find(1);
    if (!block) return "legacy Amount / VCA block disappeared";
    const Param *amount = block->find("amount");
    const Param *gain = block->find("gain");
    const Param *curve = block->find("curve");
    if (!amount || !gain || !curve) return "legacy Amount / VCA parameters disappeared";
    log.line("migrated_amount=" + std::to_string(amount->value) +
             " migrated_gain_db=" + std::to_string(gain->value) +
             " migrated_curve=" + std::to_string(curve->value));
    if (std::fabs(amount->value - 1.0f) > 1.0e-6f ||
        std::fabs(gain->value) > 1.0e-6f ||
        std::fabs(curve->value) > 1.0e-6f) {
        return "legacy Amount / VCA parameters were not migrated to dB and dry/wet semantics";
    }
    return {};
}

std::string runPureFunction(Renderer &renderer, SampleLog &log,
                            const std::string &audioPath) {
    Graph graph;
    Node *group = graph.addNode(kPureFunctionKind, 240.0f, 120.0f);
    if (!group) return "Pure Function block was not registered";
    const int groupId = group->id;
    Node *input = pureFunctionInput(graph, *group);
    Node *output = pureFunctionOutput(graph, *group);
    Node *arithmetic = graph.addNode("math.arithmetic", 400.0f, 120.0f);
    if (!input || !output || !arithmetic) {
        return "Pure Function did not create its scalar boundary blocks";
    }
    if (!output->outputPorts().empty() || output->inputPorts().size() != 1) {
        return "Pure Function Output must be an input-only sink";
    }
    arithmetic->setInt("op", 0);
    arithmetic->setFloat("bValue", 1.0f);
    std::vector<int> members = parseGroupMembers(group->pstr("members"));
    members.push_back(arithmetic->id);
    group->setText("members", formatGroupMembers(members));
    std::string why;
    if (!graph.connect(input->id, 0, arithmetic->id, 0, &why) ||
        !graph.connect(arithmetic->id, 0, output->id, 0, &why)) {
        return "could not assemble the Pure Function scalar graph: " + why;
    }

    Node *scalar = graph.addNode("math.constant", 40.0f, 0.0f);
    Node *vector = graph.addNode("math.vec3", 40.0f, 120.0f);
    Node *matrix = graph.addNode("math.matrix", 40.0f, 260.0f);
    Node *colourVector = graph.addNode("math.vec4", 40.0f, 400.0f);
    if (!scalar || !vector || !matrix || !colourVector) {
        return "could not create the Pure Function typed sources";
    }
    scalar->setFloat("value", 0.25f);
    vector->setFloat("x", 0.25f);
    vector->setFloat("y", -0.5f);
    vector->setFloat("z", 2.0f);
    colourVector->setFloat("x", 0.25f);
    colourVector->setFloat("y", 0.5f);
    colourVector->setFloat("z", 0.75f);
    colourVector->setFloat("w", 1.0f);

    const int scalarPair =
        addPureFunctionPair(graph, *group, PortType::Scalar, "Scalar lane", &why);
    const int vectorPair =
        addPureFunctionPair(graph, *group, PortType::Vec3, "Vector lane", &why);
    const int matrixPair =
        addPureFunctionPair(graph, *group, PortType::Matrix, "Matrix lane", &why);
    const int colourPair =
        addPureFunctionPair(graph, *group, PortType::Color, "Colour lane", &why);
    if (scalarPair < 0 || vectorPair < 0 || matrixPair < 0 || colourPair < 0 ||
        !graph.connect(scalar->id, 0, groupId, scalarPair, &why) ||
        !graph.connect(vector->id, 0, groupId, vectorPair, &why) ||
        !graph.connect(matrix->id, 0, groupId, matrixPair, &why) ||
        !graph.connect(colourVector->id, 0, groupId, colourPair, &why)) {
        return "could not connect the Pure Function typed pairs: " + why;
    }
    synchronizePureFunctions(graph);
    if (pureFunctionPairs(*group).size() != 4 ||
        group->inputPorts().size() != 5 || group->outputPorts().size() != 4 ||
        group->inputPorts().back().name != "Drag here to apply function") {
        return "Pure Function did not expose matching typed pairs and the reserved target";
    }

    Node *probe = graph.addNode("math.clamp", 620.0f, 120.0f);
    if (!probe) return "could not create the Pure Function feedback probe";
    members = parseGroupMembers(group->pstr("members"));
    members.push_back(probe->id);
    group->setText("members", formatGroupMembers(members));
    synchronizePureFunctions(graph);
    if (graph.canConnect(groupId, scalarPair, probe->id, 0, &why)) {
        return "a Pure Function output was allowed to feed an internal block";
    }
    Node *adc = graph.addNode("dsp.adc", 620.0f, 260.0f);
    if (adc && isPureFunctionMemberQualified(*adc)) {
        return "a non-Math block qualified as a Pure Function member";
    }
    Node *noise = graph.addNode("dsp.noise", 620.0f, 360.0f);
    if (!noise || !noise->def || noise->def->category != "Modulation") {
        return "Noise was not moved out of the Math category";
    }
    if (!Registry::instance().byCategory("Pure Function").empty()) {
        return "Pure Function boundary blocks leaked into the palette";
    }
    members = parseGroupMembers(group->pstr("members"));
    if (adc) members.push_back(adc->id);
    members.push_back(noise->id);
    group->setText("members", formatGroupMembers(members));
    synchronizePureFunctions(graph);
    members = parseGroupMembers(group->pstr("members"));
    if ((adc && std::find(members.begin(), members.end(), adc->id) != members.end()) ||
        std::find(members.begin(), members.end(), noise->id) != members.end()) {
        return "a non-Math block survived Pure Function membership cleanup";
    }

    EvalContext ctx;
    ctx.width = 128;
    ctx.height = 72;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    if (!graph.evaluate(ctx)) return graph.lastError;
    group = graph.find(groupId);
    if (!group || group->outputs.size() != 4) {
        return "Pure Function did not publish one output per typed pair";
    }
    const float scalarResult = group->outputs[0].scalar;
    const Vector3 vectorResult = group->outputs[1].vec3;
    const Matrix matrixResult = group->outputs[2].matrix;
    const Color colourResult = group->outputs[3].color;
    log.line("scalar=" + std::to_string(scalarResult) +
             " vector=" + std::to_string(vectorResult.x) + "," +
             std::to_string(vectorResult.y) + "," + std::to_string(vectorResult.z) +
             " matrix0=" + std::to_string(matrixResult.m0) +
             " matrix1=" + std::to_string(matrixResult.m1) +
             " colour=" + std::to_string(colourResult.r) + "," +
             std::to_string(colourResult.g) + "," + std::to_string(colourResult.b) + "," +
             std::to_string(colourResult.a));
    if (std::fabs(scalarResult - 1.25f) > 1.0e-5f ||
        std::fabs(vectorResult.x - 1.25f) > 1.0e-5f ||
        std::fabs(vectorResult.y - 0.5f) > 1.0e-5f ||
        std::fabs(vectorResult.z - 3.0f) > 1.0e-5f ||
        std::fabs(matrixResult.m0 - 2.0f) > 1.0e-5f ||
        std::fabs(matrixResult.m1 - 1.0f) > 1.0e-5f ||
        colourResult.r != 255 || colourResult.g != 255 || colourResult.b != 255 ||
        colourResult.a != 255) {
        return "Pure Function components were not unpacked, transformed and repacked";
    }

    Node *consumer = graph.addNode("math.clamp", 850.0f, 120.0f);
    if (!consumer || !graph.connect(groupId, scalarPair, consumer->id, 0, &why)) {
        return "could not attach a Pure Function output consumer: " + why;
    }
    const int consumerId = consumer->id;
    Project project = makeProject("Pure Function", std::move(graph), audioPath);
    std::string detail;
    auto loaded = persistSample(log, "52_pure_function", std::move(project), renderer, &detail);
    if (!loaded) return detail;
    Node *loadedGroup = loaded->graph.find(groupId);
    if (!loadedGroup || pureFunctionPairs(*loadedGroup).size() != 4 ||
        !pureFunctionInput(loaded->graph, *loadedGroup) ||
        !pureFunctionOutput(loaded->graph, *loadedGroup)) {
        return "Pure Function schema or boundary blocks did not round trip";
    }

    // Removing only the output consumer must preserve the pair. Removing the
    // corresponding input then removes the pair and any paired output links.
    loaded->graph.disconnectInput(consumerId, 0);
    pruneDisconnectedPureFunctionPairs(loaded->graph);
    loadedGroup = loaded->graph.find(groupId);
    if (!loadedGroup || pureFunctionPairs(*loadedGroup).size() != 4) {
        return "disconnecting a Pure Function output removed its port pair";
    }
    if (!loaded->graph.connect(groupId, scalarPair, consumerId, 0, &why)) {
        return "could not reattach the Pure Function output consumer: " + why;
    }
    loaded->graph.disconnectInput(groupId, scalarPair);
    pruneDisconnectedPureFunctionPairs(loaded->graph);
    loadedGroup = loaded->graph.find(groupId);
    if (!loadedGroup || pureFunctionPairs(*loadedGroup).size() != 3 ||
        loaded->graph.findInputLink(consumerId, 0) != nullptr) {
        return "disconnecting a Pure Function input did not remove its paired output";
    }

    // Scalar functions must remain transparent to the ADC -> DAC planner. The
    // outer Scalar carrier is forwarded so the inner Math graph runs per sample.
    Graph audioGraph = makeAudioBridge();
    Node *audioAdc = nullptr;
    Node *audioDac = nullptr;
    for (Node &node : audioGraph.nodes) {
        if (node.kind == "dsp.adc") audioAdc = &node;
        if (node.kind == "dsp.dac") audioDac = &node;
    }
    Node *audioFunction = audioGraph.addNode(kPureFunctionKind, 180.0f, 160.0f);
    if (!audioAdc || !audioDac || !audioFunction) {
        return "could not build the Pure Function audio-rate sample";
    }
    Node *audioInput = pureFunctionInput(audioGraph, *audioFunction);
    Node *audioOutput = pureFunctionOutput(audioGraph, *audioFunction);
    Node *scale = audioGraph.addNode("math.arithmetic", 360.0f, 160.0f);
    if (!audioInput || !audioOutput || !scale) {
        return "the audio-rate Pure Function lost its boundary blocks";
    }
    scale->setInt("op", 2);
    scale->setFloat("bValue", 0.5f);
    members = parseGroupMembers(audioFunction->pstr("members"));
    members.push_back(scale->id);
    audioFunction->setText("members", formatGroupMembers(members));
    if (!audioGraph.connect(audioInput->id, 0, scale->id, 0, &why) ||
        !audioGraph.connect(scale->id, 0, audioOutput->id, 0, &why)) {
        return "could not assemble the audio-rate Pure Function graph: " + why;
    }
    const int audioPair =
        addPureFunctionPair(audioGraph, *audioFunction, PortType::Scalar, "Audio", &why);
    audioGraph.disconnectInput(audioDac->id, 0);
    audioGraph.disconnectInput(audioDac->id, 1);
    if (audioPair < 0 ||
        !audioGraph.connect(audioAdc->id, 0, audioFunction->id, audioPair, &why) ||
        !audioGraph.connect(audioFunction->id, audioPair, audioDac->id, 0, &why) ||
        !audioGraph.connect(audioFunction->id, audioPair, audioDac->id, 1, &why)) {
        return "could not wire the audio-rate Pure Function: " + why;
    }
    const auto tone = makeTone();
    EvalContext audioCtx;
    audioCtx.fps = 60.0f;
    audioCtx.duration = 1.0;
    audioCtx.audio = tone;
    audioCtx.audioTime = 1000.0 / 48000.0;
    audioCtx.frame = 1;
    audioCtx.time = static_cast<double>(audioCtx.frame) / audioCtx.fps;
    if (!audioGraph.evaluate(audioCtx)) return audioGraph.lastError;
    audioDac = audioGraph.find(audioDac->id);
    const AudioBuffer *rendered =
        audioDac && audioDac->audioRenderOutput ? audioDac->audioRenderOutput.get() : nullptr;
    if (!rendered || rendered->channels < 2 || rendered->samples.size() < 2 ||
        audioGraph.lastAudioRateRegionsEvaluated < 1) {
        return "the audio-rate Pure Function did not produce a stereo DAC window";
    }
    const size_t sourceIndex = static_cast<size_t>(1000) * 2u;
    const float expectedLeft = tone->samples[sourceIndex] * 0.5f;
    // Both DAC channels consume the one Scalar function output, so the left
    // lane is intentionally duplicated rather than preserving ADC channel 1.
    const float expectedRight = expectedLeft;
    log.line("audio_region=" + std::to_string(audioGraph.lastAudioRateRegionsEvaluated) +
             " left=" + std::to_string(rendered->samples[0]) +
             " right=" + std::to_string(rendered->samples[1]));
    if (std::fabs(rendered->samples[0] - expectedLeft) > 1.0e-5f ||
        std::fabs(rendered->samples[1] - expectedRight) > 1.0e-5f) {
        return "the Scalar Pure Function did not stay transparent to audio-rate processing";
    }
    const int audioFunctionId = audioFunction->id;
    const int audioInputId = audioInput->id;
    const int audioOutputId = audioOutput->id;
    audioGraph.removeNode(audioFunctionId);
    if (audioGraph.find(audioInputId) || audioGraph.find(audioOutputId)) {
        return "deleting a Pure Function left its scalar boundary blocks behind";
    }
    return {};
}

std::string runAdcDacLiveRewire(Renderer &renderer, SampleLog &log,
                                const std::string &audioPath) {
    Project project = makeProject("ADC DAC live rewire", makeAudioBridge(), audioPath);
    Node *adc = nullptr;
    Node *dac = nullptr;
    for (Node &node : project.graph.nodes) {
        if (node.kind == "dsp.adc") adc = &node;
        if (node.kind == "dsp.dac") dac = &node;
    }
    if (!adc || !dac) return "could not find the ADC/DAC bridge";
    const int adcId = adc->id;
    const int dacId = dac->id;
    std::string detail;
    auto loaded = persistSample(log, "46_adc_dac_live_rewire", std::move(project), renderer,
                                &detail);
    if (!loaded) return detail;
    Node *loadedAdc = loaded->graph.find(adcId);
    Node *loadedDac = loaded->graph.find(dacId);
    if (!loadedAdc || !loadedDac) return "the ADC/DAC live-rewire sample lost a block";

    const std::string directIdentity = Exporter::audioRouteIdentity(*loaded);
    const AudioRoute directRoute = Exporter::audioRoute(*loaded);
    if (directRoute != AudioRoute::Source) {
        return "the untouched ADC/DAC bridge was not classified as a source passthrough";
    }

    const auto audio = makeTone();
    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    ctx.audio = audio;
    ctx.audioTime = 1000.0 / 48000.0;
    ctx.frame = 1;
    ctx.time = static_cast<double>(ctx.frame) / ctx.fps;
    ctx.offline = false;
    if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
    Node *directDac = loaded->graph.find(dacId);
    const AudioBuffer *directWindow =
        directDac && directDac->audioRenderOutput ? directDac->audioRenderOutput.get() : nullptr;
    if (!directWindow || directWindow->channels < 2 || directWindow->samples.size() < 2) {
        return "the untouched ADC/DAC bridge produced no stereo window";
    }
    const float directLeft = directWindow->samples[0];
    const float directRight = directWindow->samples[1];

    loaded->graph.disconnectInput(dacId, 1);
    if (!loaded->graph.connect(adcId, 0, dacId, 1)) {
        return "could not rewire the DAC's second channel during the sample";
    }
    const std::string processedIdentity = Exporter::audioRouteIdentity(*loaded);
    const AudioRoute processedRoute = Exporter::audioRoute(*loaded);
    log.line("direct_route=" + std::to_string(static_cast<int>(directRoute)) +
             " processed_route=" + std::to_string(static_cast<int>(processedRoute)));
    log.line("direct_identity=" + directIdentity);
    log.line("processed_identity=" + processedIdentity);
    if (processedRoute != AudioRoute::Processed ||
        processedIdentity == directIdentity) {
        return "mid-playback ADC/DAC rewiring did not invalidate the monitor route";
    }

    // Re-evaluate the same project frame. A stale DAC key would reuse
    // directWindow and leave the right channel untouched.
    if (!loaded->graph.evaluate(ctx)) return loaded->graph.lastError;
    Node *renderedDac = loaded->graph.find(dacId);
    const AudioBuffer *window =
        renderedDac && renderedDac->audioRenderOutput
            ? renderedDac->audioRenderOutput.get()
            : nullptr;
    if (!window || window->channels < 2 || window->samples.size() < 2) {
        return "the rewired ADC/DAC path produced no stereo window";
    }
    const float left = window->samples[0];
    const float right = window->samples[1];
    log.line("direct_left=" + std::to_string(directLeft) + " direct_right=" +
             std::to_string(directRight) + " processed_left=" + std::to_string(left) +
             " processed_right=" + std::to_string(right));
    if (std::fabs(directLeft - directRight) < 1.0e-4f ||
        std::fabs(left - directLeft) > 1.0e-5f ||
        std::fabs(left - right) > 1.0e-6f) {
        return "the graph kept rendering the pre-rewire audio path";
    }
    return {};
}

std::string runFilterImpulseTrigger(Renderer &renderer, SampleLog &log,
                                    const std::string &audioPath) {
    Graph graph;
    Node *input = graph.addNode("math.constant", 0, 0);
    Node *trigger = graph.addNode("math.constant", 0, 80);
    Node *filter = graph.addNode("mod.filter", 220, 0);
    if (!input || !trigger || !filter || !graph.connect(input->id, 0, filter->id, 0) ||
        !graph.connect(trigger->id, 0, filter->id, 3)) {
        return "could not build the Filter Trigger sample";
    }
    filter->setInt("mode", 0);
    filter->setFloat("cutoff", 100.0f);
    filter->setFloat("resonance", 0.707f);
    input->setFloat("value", 0.0f);
    trigger->setFloat("value", 0.0f);
    const int inputId = input->id;
    const int triggerId = trigger->id;
    const int filterId = filter->id;
    std::string detail;
    auto loaded = persistSample(
        log, "41_filter_impulse_trigger",
        makeProject("Filter impulse Trigger", std::move(graph), audioPath), renderer, &detail);
    if (!loaded) return detail;
    Node *loadedInput = loaded->graph.find(inputId);
    Node *loadedTrigger = loaded->graph.find(triggerId);
    Node *loadedFilter = loaded->graph.find(filterId);
    if (!loadedInput || !loadedTrigger || !loadedFilter) {
        return "the Filter Trigger sample lost a block";
    }

    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 1.0;
    int frame = 0;
    const auto evaluate = [&]() {
        ctx.frame = frame++;
        ctx.time = static_cast<double>(ctx.frame) / ctx.fps;
        if (!loaded->graph.evaluate(ctx)) return -999.0f;
        return loadedFilter->outputs[0].scalar;
    };
    const BiquadCoefficients coefficients = biquadCoefficients(0, 100.0f, 0.707f, 60.0);
    double z1 = 0.0;
    double z2 = 0.0;
    const auto reference = [&](double sample) {
        const double output = coefficients.b0 * sample + z1;
        z1 = coefficients.b1 * sample - coefficients.a1 * output + z2;
        z2 = coefficients.b2 * sample - coefficients.a2 * output;
        return static_cast<float>(output);
    };
    const float zero = evaluate();
    const float expectedZero = reference(0.0);
    loadedTrigger->setFloat("value", 1.0f);
    const float impulse = evaluate();
    const float expectedImpulse = reference(1.0);
    const float tail = evaluate();
    const float expectedTail = reference(0.0);
    const float held = evaluate();
    const float expectedHeld = reference(0.0);
    log.line("zero=" + std::to_string(zero) + " impulse=" + std::to_string(impulse) +
             " tail=" + std::to_string(tail) + " held=" + std::to_string(held));
    if (std::fabs(zero - expectedZero) > 1.0e-6f ||
        std::fabs(impulse - expectedImpulse) > 1.0e-6f ||
        std::fabs(tail - expectedTail) > 1.0e-6f ||
        std::fabs(held - expectedHeld) > 1.0e-6f) {
        return "Filter impulse was not exactly one added sample";
    }
    return {};
}

std::string runTriggerOutputs(Renderer &renderer, SampleLog &log,
                              const std::string &audioPath) {
    Graph graph;
    Node *beat = graph.addNode("time.pulse", 0, 0);
    Node *guard = graph.addNode("dbg.guard", 220, 0);
    Node *guardInput = graph.addNode("math.constant", 0, 100);
    if (!beat || !guard || !guardInput ||
        !graph.connect(guardInput->id, 0, guard->id, 0)) {
        return "could not build the Trigger output sample";
    }
    const int beatId = beat->id;
    const int guardId = guard->id;
    const int guardInputId = guardInput->id;
    std::string detail;
    auto loaded = persistSample(
        log, "42_trigger_outputs",
        makeProject("Guard and Beat Trigger outputs", std::move(graph), audioPath), renderer,
        &detail);
    if (!loaded) return detail;
    Node *loadedBeat = loaded->graph.find(beatId);
    Node *loadedGuard = loaded->graph.find(guardId);
    Node *loadedGuardInput = loaded->graph.find(guardInputId);
    if (!loadedBeat || !loadedGuard || !loadedGuardInput) {
        return "the Trigger output sample lost a block";
    }

    EvalContext ctx;
    ctx.fps = 60.0f;
    ctx.duration = 2.0;
    const auto evaluateAt = [&](double time) {
        ctx.time = time;
        ctx.frame = static_cast<int>(std::lround(time * ctx.fps));
        if (!loaded->graph.evaluate(ctx)) return false;
        return true;
    };
    const double beatTimes[] = {0.0, 0.1, 0.51, 0.6, 1.01};
    const float expectedBeat[] = {1.0f, 0.0f, 1.0f, 0.0f, 1.0f};
    for (int i = 0; i < 5; ++i) {
        if (!evaluateAt(beatTimes[i])) return loaded->graph.lastError;
        const float actual = loadedBeat->outputs[1].scalar;
        log.line("beat_time=" + std::to_string(beatTimes[i]) + " trigger=" +
                 std::to_string(actual) + " expected=" + std::to_string(expectedBeat[i]));
        if (std::fabs(actual - expectedBeat[i]) > 1.0e-6f) {
            return "Beat Pulse Trigger was not a one-evaluation beat pulse";
        }
    }

    loadedGuardInput->setFloat("value", std::numeric_limits<float>::quiet_NaN());
    if (!evaluateAt(1.2)) return loaded->graph.lastError;
    const float nanTrigger = loadedGuard->outputs[1].scalar;
    loadedGuardInput->setFloat("value", std::numeric_limits<float>::infinity());
    if (!evaluateAt(1.3)) return loaded->graph.lastError;
    const float posTrigger = loadedGuard->outputs[2].scalar;
    loadedGuardInput->setFloat("value", -std::numeric_limits<float>::infinity());
    if (!evaluateAt(1.4)) return loaded->graph.lastError;
    const float negTrigger = loadedGuard->outputs[3].scalar;
    log.line("guard_nan=" + std::to_string(nanTrigger) +
             " guard_pos=" + std::to_string(posTrigger) +
             " guard_neg=" + std::to_string(negTrigger));
    if (nanTrigger != 1.0f || posTrigger != 1.0f || negTrigger != 1.0f) {
        return "Guard abnormal-value Trigger outputs are wrong";
    }
    loadedGuardInput->setFloat("value", 0.5f);
    if (!evaluateAt(1.5)) return loaded->graph.lastError;
    if (loadedGuard->outputs[1].scalar != 0.0f || loadedGuard->outputs[2].scalar != 0.0f ||
        loadedGuard->outputs[3].scalar != 0.0f) {
        return "Guard Trigger outputs stayed high after recovery";
    }
    loadedBeat->resetSignalState();
    if (!evaluateAt(0.1)) return loaded->graph.lastError;
    const float resetQuiet = loadedBeat->outputs[1].scalar;
    if (!evaluateAt(0.51)) return loaded->graph.lastError;
    const float resetBoundary = loadedBeat->outputs[1].scalar;
    log.line("beat_reset_quiet=" + std::to_string(resetQuiet) +
             " beat_reset_boundary=" + std::to_string(resetBoundary));
    if (resetQuiet != 0.0f || resetBoundary != 1.0f) {
        return "Beat Pulse Trigger history did not return to its initial state";
    }
    return {};
}

struct Case {
    const char *name;
    const char *bug;
    std::string (*run)(Renderer &, SampleLog &, const std::string &);
};

}  // namespace

bool runRegressionSampleSuite(Renderer &renderer, const std::string &audioPath,
                              std::string *error) {
    // The suite owns this generated directory. Starting clean prevents a stale
    // log or project from a previous build being mistaken for a current sample.
    std::error_code cleanupError;
    const std::filesystem::path outputRoot(PF_TEST_OUTPUT_DIR);
    std::filesystem::remove_all(outputRoot / "logs", cleanupError);
    std::filesystem::remove_all(outputRoot / "projects", cleanupError);

    const Case cases[] = {
        {"dynamics_unconnected_input", "Dynamics read project audio without a visible Audio link",
         runDynamicsIsolation},
        {"band_unconnected_analysis", "Frequency Band read global analysis without a port",
         runBandIsolation},
        {"shader_unconnected_audio", "Shader received global audio analysis without a port",
         runShaderIsolation},
        {"shader_texture_order", "Unrelated Spectrum pass leaked its analysis texture",
         runShaderOrder},
        {"spectrum_analysis_motion", "Connected Spectrum did not follow changing Analysis data",
         runSpectrumMotion},
        {"shader_comment_ports", "Shader source comments fabricated input ports",
         runScannerComments},
        {"shader_uniform_spacing", "Whitespace inside uUser slot syntax hid scalar ports",
         runScannerSpacing},
        {"shader_string_literals", "Tokens in shader string literals fabricated input ports",
         runScannerLiterals},
        {"shader_link_remap", "Shader port changes rerouted existing link indices", runRemap},
        {"shader_port_metadata", "Shader metadata did not define named typed port controls",
         runShaderMetadata},
        {"shader_metadata_fallback", "Malformed Shader metadata did not fall back safely",
         runShaderMetadataFallback},
        {"shader_legacy_port_schema",
         "Version 2 Shader port indexes were not remapped by metadata binding",
         runShaderLegacyPortSchema},
        {"morph_mask_render", "Morph Mask geometry, colours or persistence were broken",
         runMorphMask},
        {"morph_mask_self_intersection",
         "Self-intersecting Morph Mask borders left uncovered fill regions",
         runMorphMaskSelfIntersection},
        {"audio_end_padding", "Audio-rate region truncated at source end instead of padding silence",
         runSourceEndPadding},
        {"export_state_isolation", "Preview DSP state contaminated offline export",
         runExportIsolation},
        {"audio_progress_units", "Audio pre-pass progress was reported as video FPS",
         runAudioProgressUnits},
        {"bounded_audio_padding", "Unbounded apad/-shortest retained a huge ffmpeg queue",
         runBoundedAudioPadding},
        {"failed_export_isolation", "Cancelled export mutated editor graph state",
         runFailedExport},
        {"partial_source_seek", "Partial Source export used only trimStart for audio seek",
         runPartialSeek},
        {"multichannel_monitor", "Processed monitor assumed stereo for non-DAC sources",
         runMultichannel},
        {"persistent_feedback_reset", "Feedback texture survived project switch",
         runPersistentReset},
        {"stale_audio_features", "Audio feature uniforms survived loss of analysis input",
         runStaleFeatures},
        {"ffmpeg_final_exit", "Exporter ignored a final non-zero ffmpeg status and left output",
         runEncoderFailure},
        {"same_frame_evaluation", "Stateful graph advanced more than once for one project frame",
         runFrameCoalescing},
        {"channel_matrix", "ADC/DAC bridge assumed a fixed channel count", runChannelMatrix},
        {"sample_rate_frame_rate_matrix",
         "Audio bridge assumed one sample rate or frame rate", runRateMatrix},
        {"audio_decode_channels", "Audio import forced every source to stereo",
         runDecodedChannels},
        {"decoded_audio_budget", "Compressed file size was mistaken for decoded memory use",
         runDecodedBudget},
        {"async_load_replacement", "Replacing a background load joined the old decoder",
         runAsyncCancellation},
        {"same_rate_adc_domains", "Independent ADC/DAC domains shared one scheduler",
         runAudioDomains},
        {"dac_without_audio_dependency",
         "Synthesised DAC read project media through an invisible dependency",
         runDacWithoutAudio},
        {"chained_audio_domains",
         "Frame-rate audio processor between ADC domains was scheduled after both",
         runChainedAudioDomains},
        {"processed_end_padding", "Processed export stopped at source EOF instead of padding",
         runProcessedEndPadding},
        {"fractional_export_window", "Fractional export boundaries rounded inconsistently",
         runFractionalWindow},
        {"video_pass_audio_reuse", "Video pass re-rendered audio-only ADC/DAC branches",
         runVideoPassReuse},
        {"timeline_waveform_duration",
         "Manual project duration did not zoom the timeline audio overview",
         runTimelineWaveformDuration},
        {"node_spawn_zoom", "New blocks spawned outside the visible canvas when zoomed",
         runNodeSpawnZoom},
        {"saved_media_metadata", "Opened projects trusted stale saved media metadata",
         runMediaMetadata},
        {"direct_preview_clock", "Direct-source preview integrated wall time instead of audio",
         runPreviewClock},
        {"failed_import_rollback", "A failed media decode replaced the current project media",
         runImportRollback},
        {"analysis_after_audio_end", "Analysis stayed reactive after the source ended",
         runAnalysisAfterEnd},
        {"automation_easing_roundtrip",
         "Curve easing families and IN/OUT/INOUT modes changed across save/load",
         runAutomationEasing},
        {"automation_loop_phase",
         "Inspector curve playhead used absolute timeline phase instead of Loop phase",
         runAutomationLoopPhase},
        {"automation_curve_normalization",
         "Hand-edited curve keys bypassed sorting, range and easing validation",
         runCurveNormalization},
        {"trigger_alias_edge",
         "Trigger was not Scalar-compatible or fired outside the rising threshold edge",
         runTriggerAliasEdge},
        {"ringbuffer_triggers",
         "Ringbuffer Trigger actions did not clear or reset phase on a rising edge",
         runRingbufferTriggers},
        {"modulo_counter_state",
         "Modulo Counter did not retain, wrap or normalize its integer state",
         runModuloCounterState},
        {"filter_impulse_trigger",
         "Signal Filter Trigger did not inject exactly one sample of +1",
         runFilterImpulseTrigger},
        {"trigger_outputs",
         "Guard or Beat Pulse Trigger outputs did not report their active condition",
         runTriggerOutputs},
        {"amount_vca_semantics",
         "Amount / VCA duplicated gain and ignored shaping or unit quantization",
         runAmountVcaSemantics},
        {"amount_vca_migration",
         "Legacy Amount / VCA linear gain was not migrated to dry/wet dB semantics",
         runAmountVcaMigration},
        {"adc_dac_live_rewire",
         "ADC/DAC rewiring during playback did not invalidate the monitor route",
         runAdcDacLiveRewire},
        {"pure_function",
         "Pure Function typed component flow, membership or pair lifecycle was broken",
         runPureFunction},
    };

    bool ok = true;
    std::vector<std::string> failures;
    for (const Case &test : cases) {
        SampleLog log;
        if (!log.open(test.name)) {
            failures.push_back(std::string(test.name) + ": could not open log");
            ok = false;
            continue;
        }
        log.line("sample=" + std::string(test.name));
        log.line("bug=" + std::string(test.bug));
        log.line("profile_level=" + std::to_string(PF_PROFILE_LEVEL));
        const auto start = Clock::now();
        const std::string detail = test.run(renderer, log, audioPath);
        const double elapsed =
            std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        log.line("wall_ms=" + std::to_string(elapsed));
        log.line(std::string("result=") + (detail.empty() ? "PASS" : "FAIL"));
        if (!detail.empty()) log.line("detail=" + detail);
        log.file.flush();
        if (!detail.empty()) {
            ok = false;
            failures.push_back(std::string(test.name) + ": " + detail);
            std::printf("  sample   : FAIL %-28s %s\n", test.name, detail.c_str());
        } else {
            std::printf("  sample   : PASS %-28s %s\n", test.name, log.path.c_str());
        }
    }
    if (!ok && error) {
        *error = std::to_string(failures.size()) + " regression sample(s) failed";
        for (const std::string &failure : failures) *error += "\n  " + failure;
    }
    return ok;
}

}  // namespace pf
