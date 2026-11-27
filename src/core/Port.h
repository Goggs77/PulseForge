// Port types, values flowing between blocks, and the parameter model shared by
// the inspector, the pipeline evaluator and project serialisation.
#pragma once

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "raylib.h"

namespace pf {

// ---------------------------------------------------------------------------
// Port types
// ---------------------------------------------------------------------------

enum class PortType : int {
    None = 0,
    Audio,     // a decoded clip
    Analysis,  // per-frame spectral analysis
    Scalar,    // a single float, the currency of modulation
    Color,
    Image,     // a GPU render target
    Text,
    Vec2,      // 2D vector
    Vec3,      // 3D vector
    Vec4,      // 4D vector
    Matrix,    // 4x4 matrix
    Trigger,   // Scalar alias whose rising edge invokes a block action
};

const char *portTypeName(PortType type);
Color portTypeColor(PortType type);

// Trigger is an alias for Scalar at runtime. It has a distinct graph colour and
// intent, but can be mixed with any Scalar source or destination.
inline bool isScalarLikePort(PortType type) {
    return type == PortType::Scalar || type == PortType::Trigger;
}

// A source port may feed a target port when the types match. Vectors may also
// widen (Vector2 -> Vector3 -> Vector4) with the missing components filled in
// with zero, which keeps the matrix and vector blocks composable.
inline bool portTypeCompatible(PortType from, PortType to) {
    if (from == to) return true;
    if (isScalarLikePort(from) && isScalarLikePort(to)) return true;
    if (to == PortType::Vec3 && from == PortType::Vec2) return true;
    if (to == PortType::Vec4 && (from == PortType::Vec2 || from == PortType::Vec3)) return true;
    if ((to == PortType::Color && from == PortType::Vec4) ||
        (to == PortType::Vec4 && from == PortType::Color)) {
        return true;
    }
    return false;
}


// ---------------------------------------------------------------------------
// Payloads
// ---------------------------------------------------------------------------

struct AudioBuffer {
    std::vector<float> samples;  // interleaved
    int channels = 1;
    int sampleRate = 48000;
    long long frameCount = 0;  // samples per channel
    // Position of samples[0] inside the source clip. Rendered buffers (Dynamics,
    // DAC) only carry the frames produced so far, so consumers need this to map
    // a playback time onto the buffer; a whole decoded clip starts at 0.
    long long startFrame = 0;

    double duration() const {
        return sampleRate > 0 ? static_cast<double>(frameCount) / sampleRate : 0.0;
    }

    // Downmixed sample at a frame position, linearly interpolated.
    float monoAt(double frame) const;
    float mono(int frame) const { return monoAt(frame); }
};

using AudioPtr = std::shared_ptr<const AudioBuffer>;

struct AnalysisFrame {
    float rms = 0.0f;
    float level = 0.0f;  // smoothed RMS, 0..1
    float flux = 0.0f;
    float onset = 0.0f;  // 0..1 transient strength
    std::vector<float> bands;  // bandCount magnitudes, 0..1
};

struct AnalysisData {
    int sampleRate = 48000;
    int fftSize = 2048;
    int hopSize = 512;
    int bandCount = 64;
    int spectrumBins = 256;  // log-spaced bins kept for the GPU texture
    double duration = 0.0;  // span from originTime, not an absolute end time
    // Time of frames[0]; a live single-window analysis sets this to the start
    // of its window so time-based lookups still land on frame 0.
    double originTime = 0.0;
    // Audio the analysis was computed from, used by the Spectrum block to show
    // the matching waveform. May be null for synthetic test data.
    AudioPtr source;
    std::vector<AnalysisFrame> frames;
    // frames.size() * spectrumBins magnitudes, normalised to 0..1
    std::vector<float> spectrum;
    double computeSeconds = 0.0;

    double frameTime(size_t index) const {
        return originTime + static_cast<double>(index) * hopSize / sampleRate;
    }
    bool coversTime(double time) const {
        if (frames.empty()) return false;
        return time >= originTime &&
               (duration <= 0.0 || time < originTime + duration);
    }
    size_t frameIndexAt(double time) const;
    const AnalysisFrame *frameAt(double time) const;
    float bandAt(double time, int band) const;
    // kind: 0 = rms, 1 = level, 2 = flux, 3 = onset
    float valueAt(double time, int kind) const;
    const float *spectrumRow(double time) const;
};

// GPU render target handed between Image ports. Owned by the Renderer's target
// pool; the shared_ptr keeps it alive while a frame is being evaluated.
struct ImageBuffer {
    RenderTexture2D texture{};
    int width = 0;
    int height = 0;
    bool valid() const { return texture.id != 0; }
};
using ImageBufferPtr = std::shared_ptr<ImageBuffer>;
using AnalysisPtr = std::shared_ptr<const AnalysisData>;

struct Value {
    PortType type = PortType::None;
    float scalar = 0.0f;
    Color color = WHITE;
    std::string text;
    Vector2 vec2{};
    Vector3 vec3{};
    Vector4 vec4{};
    Matrix matrix{};
    AudioPtr audio;
    // A Scalar derived from an Audio stream carries that stream (ADC sets it,
    // scalar blocks propagate it) so a DAC further down can apply the processed
    // value to the waveform sample-accurately instead of synthesising DC.
    AudioPtr carrier;
    AnalysisPtr analysis;
    ImageBufferPtr image;

    static Value makeScalar(float v) {
        Value out;
        out.type = PortType::Scalar;
        out.scalar = v;
        return out;
    }
    void setScalar(float v) {
        type = PortType::Scalar;
        scalar = v;
        if (!text.empty()) text.clear();
        if (audio) audio.reset();
        if (carrier) carrier.reset();
        if (analysis) analysis.reset();
        if (image) image.reset();
    }
    static Value makeColor(Color c) {
        Value out;
        out.type = PortType::Color;
        out.color = c;
        return out;
    }
    static Value makeVec2(Vector2 v) {
        Value out;
        out.type = PortType::Vec2;
        out.vec2 = v;
        return out;
    }
    static Value makeVec3(Vector3 v) {
        Value out;
        out.type = PortType::Vec3;
        out.vec3 = v;
        return out;
    }
    static Value makeVec4(Vector4 v) {
        Value out;
        out.type = PortType::Vec4;
        out.vec4 = v;
        return out;
    }
    static Value makeMatrix(Matrix m) {
        Value out;
        out.type = PortType::Matrix;
        out.matrix = m;
        return out;
    }
    static Value makeImage(ImageBufferPtr img) {
        Value out;
        out.type = PortType::Image;
        out.image = std::move(img);
        return out;
    }
    float asScalar(float fallback = 0.0f) const {
        return isScalarLikePort(type) ? scalar : fallback;
    }
};

// Converts a value for a target port, widening vectors and padding with zero,
// and producing an empty value when the types are not compatible.
Value convertValue(const Value &source, PortType target);
// ---------------------------------------------------------------------------
// Parameters
// ---------------------------------------------------------------------------

struct Keyframe {
    double time = 0.0;
    float value = 0.0f;
    // Encoded with curveEasingId(). The legacy ids remain stable: 0 linear,
    // 1 quadratic-in, 2 quadratic-out, 3 cubic-in/out and 4 step.
    int easing = 0;
};

enum class CurveEasingFamily : int {
    Linear = 0,
    Quadratic,
    Cubic,
    Sine,
    Exponential,
    Spring,
    Step,
};

enum class CurveEasingMode : int {
    In = 0,
    Out,
    InOut,
};

// Easing belongs to the segment arriving at this key and is therefore selected
// on the destination key. Linear and Step have no directional mode.
int curveEasingId(CurveEasingFamily family, CurveEasingMode mode);
CurveEasingFamily curveEasingFamily(int easing);
CurveEasingMode curveEasingMode(int easing);
const char *curveEasingFamilyName(CurveEasingFamily family);
const char *curveEasingModeName(CurveEasingMode mode);
int normalizeCurveEasing(int easing);

enum class ParamKind : int {
    Float = 0,
    Int,
    Bool,
    Color,
    Text,
    Enum,
    File,
    Curve,   // keyframed automation
    Wave,    // LFO shape selector
    Band,    // frequency band selector
    Matrix,  // NxN numeric grid edited as input boxes
    Region,  // closed 2D point/tangent path edited on a canvas
};

struct Param {
    std::string key;
    std::string label;
    ParamKind kind = ParamKind::Float;
    std::string group;

    float value = 0.0f;      // Float / Int
    float minValue = 0.0f;
    float maxValue = 1.0f;
    float step = 0.0f;       // 0 = continuous
    // Normalized detent spacing for pointer dragging. Zero keeps the legacy
    // absolute `step`; logarithmic tracks still snap by position percentage.
    float snapPercent = 0.0f;
    // printf format for the value readout; empty picks a default from the kind
    // ("%.3g", or "%.0f Hz" for logarithmic parameters).
    std::string valueFormat;
    // Frequency-style parameters: the slider tracks logarithmically and the
    // value readout is a rounded integer, which matches how the analysis
    // itself maps Hz.
    bool logarithmic = false;

    bool boolean = false;
    Color color = WHITE;
    std::string text;                    // Text / File / Enum
    std::vector<std::string> options;    // Enum
    std::vector<Keyframe> keys;          // Curve
    std::vector<float> values;           // Matrix grid (row major, 16 entries)
    int matrixSize = 4;                  // active NxN sub-grid for Matrix params
    std::vector<Vector2> regionPoints;    // Region anchors
    std::vector<Vector2> regionTangents;  // per-anchor tangent vectors
    std::string hint;                    // File extension filter, e.g. ".glsl"
    // Text parameters edited in a multi-line box that keeps real line breaks
    // (the Sticky Note's text).
    bool multiline = false;

    int intValue() const { return static_cast<int>(std::lround(value)); }
    void setInt(int v) { value = static_cast<float>(v); }
    float normalized() const {
        return (maxValue > minValue) ? (value - minValue) / (maxValue - minValue) : 0.0f;
    }
    void setNormalized(float t) { value = minValue + std::clamp(t, 0.0f, 1.0f) * (maxValue - minValue); }
    // Evaluates the Curve kind at the given time.
    float evalCurve(double time) const;
};

// The time window a curve key may be dragged inside: it stops at the key before
// and the key after it, so dragging can never reorder the curve. The outer keys
// fall back to the editor's 0..1 time axis.
struct CurveKeyBounds {
    double lo = 0.0;
    double hi = 1.0;
};
CurveKeyBounds curveKeyBounds(const Param &curve, size_t index);
// Sorts keys, clamps finite time/value data into the editor's domain and maps
// unknown easing ids to Linear. Loaded projects pass through this once so every
// renderer can assume ascending keys without revalidating them per frame.
void normalizeCurve(Param *curve);

Param makeParam(const std::string &key, const std::string &label, float value, float minValue,
                float maxValue, float step = 0.0f, const std::string &group = std::string(),
                bool logarithmic = false, float snapPercent = 0.0f);
Param makeIntParam(const std::string &key, const std::string &label, int value, int minValue,
                   int maxValue, const std::string &group = std::string());
Param makeBoolParam(const std::string &key, const std::string &label, bool value,
                    const std::string &group = std::string());
Param makeColorParam(const std::string &key, const std::string &label, Color value,
                     const std::string &group = std::string());
Param makeEnumParam(const std::string &key, const std::string &label,
                    const std::vector<std::string> &options, int index,
                    const std::string &group = std::string());
Param makeTextParam(const std::string &key, const std::string &label, const std::string &value,
                    const std::string &group = std::string());
Param makeFileParam(const std::string &key, const std::string &label, const std::string &value,
                    const std::string &extension, const std::string &group = std::string());
Param makeCurveParam(const std::string &key, const std::string &label);
Param makeMatrixParam(const std::string &key, const std::string &label, int size);

// Row-major accessor for Matrix params.
inline float matrixParamValue(const Param &param, int row, int column) {
    const size_t index = static_cast<size_t>(row) * 4u + static_cast<size_t>(column);
    return index < param.values.size() ? param.values[index] : (row == column ? 1.0f : 0.0f);
}

// ---------------------------------------------------------------------------
// Small shared helpers
// ---------------------------------------------------------------------------

// 0..1 soft clip, useful for signal shaping.
inline float softClip(float x) { return x / (1.0f + std::fabs(x)); }
inline float lerp(float a, float b, float t) { return a + (b - a) * t; }
inline float normalize01(float value, float lo, float hi) {
    if (hi <= lo) return 0.0f;
    return std::clamp((value - lo) / (hi - lo), 0.0f, 1.0f);
}
inline float snapSliderFraction(float fraction, float snapPercent) {
    fraction = std::clamp(fraction, 0.0f, 1.0f);
    if (snapPercent <= 0.0f) return fraction;
    return std::clamp(std::round(fraction / snapPercent) * snapPercent, 0.0f, 1.0f);
}
Color colorFromHsv(float h, float s, float v, float a = 1.0f);
// Inverse of colorFromHsv; h, s and v are returned in 0..1.
void colorToHsv(Color color, float *h, float *s, float *v);
Color paramColorAt(const Param &param);

// ---------------------------------------------------------------------------
// Biquad (RBJ cookbook, transposed direct form II)
// ---------------------------------------------------------------------------

// mode: 0 = low pass, 1 = high pass, 2 = band pass.
struct BiquadCoefficients {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0;
    double a1 = 0.0, a2 = 0.0;
    bool valid = false;
};

BiquadCoefficients biquadCoefficients(int mode, double cutoffHz, double q, double sampleRate);
// Magnitude response in dB at `freqHz`, used by the Signal Filter plot.
double biquadMagnitudeDb(const BiquadCoefficients &coefficients, double freqHz, double sampleRate);

}  // namespace pf
