#include "core/Port.h"

#include <algorithm>
#include <cmath>

namespace pf {

const char *portTypeName(PortType type) {
    switch (type) {
        case PortType::Audio: return "Audio";
        case PortType::Analysis: return "Analysis";
        case PortType::Scalar: return "Scalar";
        case PortType::Color: return "Color";
        case PortType::Image: return "Image";
        case PortType::Text: return "Text";
        case PortType::Vec2: return "Vector2";
        case PortType::Vec3: return "Vector3";
        case PortType::Vec4: return "Vector4";
        case PortType::Matrix: return "Matrix";
        case PortType::Trigger: return "Trigger";
        default: return "None";
    }
}

Color portTypeColor(PortType type) {
    switch (type) {
        case PortType::Audio: return Color{240, 176, 64, 255};
        case PortType::Analysis: return Color{128, 216, 128, 255};
        case PortType::Scalar: return Color{120, 190, 255, 255};
        case PortType::Color: return Color{236, 120, 200, 255};
        case PortType::Image: return Color{190, 140, 255, 255};
        case PortType::Text: return Color{220, 220, 220, 255};
        case PortType::Vec2: return Color{130, 226, 214, 255};
        case PortType::Vec3: return Color{150, 200, 246, 255};
        case PortType::Vec4: return Color{186, 178, 250, 255};
        case PortType::Matrix: return Color{246, 206, 140, 255};
        case PortType::Trigger: return Color{255, 203, 92, 255};
        default: return GRAY;
    }
}

Value convertValue(const Value &source, PortType target) {
    if (source.type == target) return source;
    if (isScalarLikePort(source.type) && isScalarLikePort(target)) {
        // Trigger is represented by the same scalar payload internally.
        return Value::makeScalar(source.scalar);
    }
    if (target == PortType::Vec3 && source.type == PortType::Vec2) {
        return Value::makeVec3(Vector3{source.vec2.x, source.vec2.y, 0.0f});
    }
    if (target == PortType::Vec4 && source.type == PortType::Vec2) {
        return Value::makeVec4(Vector4{source.vec2.x, source.vec2.y, 0.0f, 0.0f});
    }
    if (target == PortType::Vec4 && source.type == PortType::Vec3) {
        return Value::makeVec4(Vector4{source.vec3.x, source.vec3.y, source.vec3.z, 0.0f});
    }
    if (target == PortType::Vec4 && source.type == PortType::Color) {
        return Value::makeVec4(Vector4{source.color.r / 255.0f, source.color.g / 255.0f,
                                       source.color.b / 255.0f, source.color.a / 255.0f});
    }
    if (target == PortType::Color && source.type == PortType::Vec4) {
        const auto channel = [](float value) {
            return static_cast<unsigned char>(
                std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
        };
        return Value::makeColor(Color{channel(source.vec4.x), channel(source.vec4.y),
                                      channel(source.vec4.z), channel(source.vec4.w)});
    }
    return Value{};
}

// ---------------------------------------------------------------------------
// AudioBuffer
// ---------------------------------------------------------------------------

float AudioBuffer::monoAt(double frame) const {
    if (frameCount <= 0 || channels <= 0 || samples.empty()) return 0.0f;
    if (frame <= 0.0) {
        return channels == 1 ? samples[0]
                             : (samples[0] + samples[std::min(1, channels - 1)]) * 0.5f;
    }
    const double maxFrame = static_cast<double>(frameCount - 1);
    if (frame >= maxFrame) {
        const size_t base = static_cast<size_t>(frameCount - 1) * channels;
        float sum = 0.0f;
        for (int c = 0; c < channels; ++c) sum += samples[base + static_cast<size_t>(c)];
        return sum / channels;
    }
    const size_t i0 = static_cast<size_t>(frame);
    const size_t i1 = i0 + 1;
    const float t = static_cast<float>(frame - static_cast<double>(i0));
    float a = 0.0f, b = 0.0f;
    for (int c = 0; c < channels; ++c) {
        a += samples[i0 * static_cast<size_t>(channels) + static_cast<size_t>(c)];
        b += samples[i1 * static_cast<size_t>(channels) + static_cast<size_t>(c)];
    }
    a /= channels;
    b /= channels;
    return a + (b - a) * t;
}

// ---------------------------------------------------------------------------
// AnalysisData
// ---------------------------------------------------------------------------

size_t AnalysisData::frameIndexAt(double time) const {
    if (frames.empty()) return 0;
    if (hopSize <= 0 || sampleRate <= 0) return 0;
    const double index = (time - originTime) * sampleRate / hopSize;
    if (index <= 0.0) return 0;
    const size_t last = frames.size() - 1;
    if (index >= static_cast<double>(last)) return last;
    return static_cast<size_t>(index);
}

const AnalysisFrame *AnalysisData::frameAt(double time) const {
    if (frames.empty()) return nullptr;
    return &frames[frameIndexAt(time)];
}

float AnalysisData::bandAt(double time, int band) const {
    const AnalysisFrame *frame = frameAt(time);
    if (!frame || frame->bands.empty()) return 0.0f;
    const int index = std::clamp(band, 0, static_cast<int>(frame->bands.size()) - 1);
    return frame->bands[static_cast<size_t>(index)];
}

float AnalysisData::valueAt(double time, int kind) const {
    const AnalysisFrame *frame = frameAt(time);
    if (!frame) return 0.0f;
    switch (kind) {
        case 0: return frame->rms;
        case 1: return frame->level;
        case 2: return frame->flux;
        case 3: return frame->onset;
        default: return 0.0f;
    }
}

const float *AnalysisData::spectrumRow(double time) const {
    if (spectrum.empty() || spectrumBins <= 0) return nullptr;
    const size_t frameIndex = frameIndexAt(time);
    const size_t offset = frameIndex * static_cast<size_t>(spectrumBins);
    if (offset + static_cast<size_t>(spectrumBins) > spectrum.size()) {
        return spectrum.data() + (spectrum.size() - static_cast<size_t>(spectrumBins));
    }
    return spectrum.data() + offset;
}

// ---------------------------------------------------------------------------
// Parameters
// ---------------------------------------------------------------------------

Param makeParam(const std::string &key, const std::string &label, float value, float minValue,
                float maxValue, float step, const std::string &group, bool logarithmic,
                float snapPercent) {
    Param p;
    p.key = key;
    p.label = label;
    p.kind = ParamKind::Float;
    p.value = value;
    p.minValue = minValue;
    p.maxValue = maxValue;
    p.step = step;
    p.group = group;
    p.logarithmic = logarithmic;
    if (snapPercent > 0.0f) {
        p.snapPercent = std::clamp(snapPercent, 0.0f, 1.0f);
    } else if (step > 0.0f && maxValue > minValue) {
        // Existing step values become equivalent normalized detent grids.
        p.snapPercent = std::clamp(step / (maxValue - minValue), 0.0f, 1.0f);
    }
    return p;
}

Param makeIntParam(const std::string &key, const std::string &label, int value, int minValue,
                   int maxValue, const std::string &group) {
    Param p;
    p.key = key;
    p.label = label;
    p.kind = ParamKind::Int;
    p.value = static_cast<float>(value);
    p.minValue = static_cast<float>(minValue);
    p.maxValue = static_cast<float>(maxValue);
    p.step = 1.0f;
    p.group = group;
    return p;
}

Param makeBoolParam(const std::string &key, const std::string &label, bool value,
                    const std::string &group) {
    Param p;
    p.key = key;
    p.label = label;
    p.kind = ParamKind::Bool;
    p.boolean = value;
    p.group = group;
    return p;
}

Param makeColorParam(const std::string &key, const std::string &label, Color value,
                     const std::string &group) {
    Param p;
    p.key = key;
    p.label = label;
    p.kind = ParamKind::Color;
    p.color = value;
    p.group = group;
    return p;
}

Param makeEnumParam(const std::string &key, const std::string &label,
                    const std::vector<std::string> &options, int index, const std::string &group) {
    Param p;
    p.key = key;
    p.label = label;
    p.kind = ParamKind::Enum;
    p.options = options;
    p.value = static_cast<float>(std::clamp(index, 0, static_cast<int>(options.size()) - 1));
    p.minValue = 0.0f;
    p.maxValue = static_cast<float>(options.empty() ? 0 : options.size() - 1);
    p.step = 1.0f;
    p.group = group;
    return p;
}

Param makeTextParam(const std::string &key, const std::string &label, const std::string &value,
                    const std::string &group) {
    Param p;
    p.key = key;
    p.label = label;
    p.kind = ParamKind::Text;
    p.text = value;
    p.group = group;
    return p;
}

Param makeFileParam(const std::string &key, const std::string &label, const std::string &value,
                    const std::string &extension, const std::string &group) {
    Param p;
    p.key = key;
    p.label = label;
    p.kind = ParamKind::File;
    p.text = value;
    p.hint = extension;
    p.group = group;
    return p;
}

Param makeCurveParam(const std::string &key, const std::string &label) {
    Param p;
    p.key = key;
    p.label = label;
    p.kind = ParamKind::Curve;
    p.minValue = 0.0f;
    p.maxValue = 1.0f;
    p.keys.push_back(Keyframe{0.0, 0.0f, 0});
    p.keys.push_back(Keyframe{1.0, 1.0f, 0});
    return p;
}

Param makeMatrixParam(const std::string &key, const std::string &label, int size) {
    Param p;
    p.key = key;
    p.label = label;
    p.kind = ParamKind::Matrix;
    p.matrixSize = std::clamp(size, 2, 4);
    p.values.assign(16, 0.0f);
    for (int i = 0; i < 4; ++i) p.values[static_cast<size_t>(i * 4 + i)] = 1.0f;
    return p;
}

namespace {

float easeInOutQuad(float t) {
    return t < 0.5f ? 2.0f * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 2.0f) * 0.5f;
}

float easeInOutCubic(float t) {
    // Keep the historical Smooth easing bit-exact for old project files.
    return t * t * (3.0f - 2.0f * t);
}

float easeSpringOut(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    constexpr float c4 = 6.28318530718f / 3.0f;
    float value = std::pow(2.0f, -10.0f * t) *
                      std::sin((t * 10.0f - 0.75f) * c4) +
                  1.0f;
    // Reflect overshoot back below the target. The motion still visibly bounces,
    // but a unipolar automation never exceeds 1 or drives a scalar below 0.
    if (value > 1.0f) value = 2.0f - value;
    return std::clamp(value, 0.0f, 1.0f);
}

float easeSpringIn(float t) { return 1.0f - easeSpringOut(1.0f - t); }
float easeSpringInOut(float t) {
    return t < 0.5f ? 0.5f * easeSpringIn(t * 2.0f)
                    : 0.5f * easeSpringOut(t * 2.0f - 1.0f) + 0.5f;
}

float easedFraction(int easing, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    switch (normalizeCurveEasing(easing)) {
        case 1: return t * t;                                      // quadratic in
        case 2: return 1.0f - (1.0f - t) * (1.0f - t);            // quadratic out
        case 3: return easeInOutCubic(t);                          // cubic in/out
        case 4: return 0.0f;                                       // step
        case 5: return easeInOutQuad(t);                           // quadratic in/out
        case 6: return t * t * t;                                  // cubic in
        case 7: return 1.0f - std::pow(1.0f - t, 3.0f);           // cubic out
        case 8: return 1.0f - std::cos(t * 1.57079632679f);        // sine in
        case 9: return std::sin(t * 1.57079632679f);               // sine out
        case 10: return -(std::cos(3.14159265359f * t) - 1.0f) * 0.5f;  // sine in/out
        case 11:
            return t <= 0.0f ? 0.0f : std::pow(2.0f, 10.0f * t - 10.0f);
        case 12:
            return t >= 1.0f ? 1.0f : 1.0f - std::pow(2.0f, -10.0f * t);
        case 13:
            if (t <= 0.0f) return 0.0f;
            if (t >= 1.0f) return 1.0f;
            return t < 0.5f ? std::pow(2.0f, 20.0f * t - 10.0f) * 0.5f
                            : (2.0f - std::pow(2.0f, -20.0f * t + 10.0f)) * 0.5f;
        case 14: return easeSpringIn(t);
        case 15: return easeSpringOut(t);
        case 16: return easeSpringInOut(t);
        default: return t;
    }
}

}  // namespace

int curveEasingId(CurveEasingFamily family, CurveEasingMode mode) {
    switch (family) {
        case CurveEasingFamily::Linear: return 0;
        case CurveEasingFamily::Step: return 4;
        case CurveEasingFamily::Quadratic:
            return mode == CurveEasingMode::In ? 1 : (mode == CurveEasingMode::Out ? 2 : 5);
        case CurveEasingFamily::Cubic:
            return mode == CurveEasingMode::In ? 6 : (mode == CurveEasingMode::Out ? 7 : 3);
        case CurveEasingFamily::Sine:
            return mode == CurveEasingMode::In ? 8 : (mode == CurveEasingMode::Out ? 9 : 10);
        case CurveEasingFamily::Exponential:
            return mode == CurveEasingMode::In ? 11 : (mode == CurveEasingMode::Out ? 12 : 13);
        case CurveEasingFamily::Spring:
            return mode == CurveEasingMode::In ? 14 : (mode == CurveEasingMode::Out ? 15 : 16);
    }
    return 0;
}

CurveEasingFamily curveEasingFamily(int easing) {
    switch (normalizeCurveEasing(easing)) {
        case 1:
        case 2:
        case 5: return CurveEasingFamily::Quadratic;
        case 3:
        case 6:
        case 7: return CurveEasingFamily::Cubic;
        case 8:
        case 9:
        case 10: return CurveEasingFamily::Sine;
        case 11:
        case 12:
        case 13: return CurveEasingFamily::Exponential;
        case 14:
        case 15:
        case 16: return CurveEasingFamily::Spring;
        case 4: return CurveEasingFamily::Step;
        default: return CurveEasingFamily::Linear;
    }
}

CurveEasingMode curveEasingMode(int easing) {
    switch (normalizeCurveEasing(easing)) {
        case 1:
        case 6:
        case 8:
        case 11:
        case 14: return CurveEasingMode::In;
        case 2:
        case 7:
        case 9:
        case 12:
        case 15: return CurveEasingMode::Out;
        default: return CurveEasingMode::InOut;
    }
}

const char *curveEasingFamilyName(CurveEasingFamily family) {
    switch (family) {
        case CurveEasingFamily::Linear: return "Linear";
        case CurveEasingFamily::Quadratic: return "Quadratic";
        case CurveEasingFamily::Cubic: return "Cubic";
        case CurveEasingFamily::Sine: return "Sine";
        case CurveEasingFamily::Exponential: return "Exponential";
        case CurveEasingFamily::Spring: return "Spring";
        case CurveEasingFamily::Step: return "Step";
    }
    return "Linear";
}

const char *curveEasingModeName(CurveEasingMode mode) {
    switch (mode) {
        case CurveEasingMode::In: return "IN";
        case CurveEasingMode::Out: return "OUT";
        case CurveEasingMode::InOut: return "INOUT";
    }
    return "INOUT";
}

int normalizeCurveEasing(int easing) { return easing >= 0 && easing <= 16 ? easing : 0; }

float Param::evalCurve(double time) const {
    if (keys.empty()) return value;
    if (keys.size() == 1) return keys.front().value;
    if (time <= keys.front().time) return keys.front().value;
    if (time >= keys.back().time) return keys.back().value;
    // Audio-rate Automation evaluates this several times per key per sample.
    // Loading normalizes ordering; the search keeps that path logarithmic.
    const auto it = std::lower_bound(
        keys.begin() + 1, keys.end(), time,
        [](const Keyframe &key, double moment) { return key.time < moment; });
    const size_t index = static_cast<size_t>(it - keys.begin());
    const Keyframe &a = keys[index - 1];
    const Keyframe &b = keys[index];
    const double span = b.time - a.time;
    if (span <= 1e-9) return b.value;
    const float t = static_cast<float>((time - a.time) / span);
    return lerp(a.value, b.value, easedFraction(b.easing, t));
}

CurveKeyBounds curveKeyBounds(const Param &curve, size_t index) {
    CurveKeyBounds bounds;
    if (index >= curve.keys.size()) return bounds;
    if (index > 0) bounds.lo = curve.keys[index - 1].time;
    if (index + 1 < curve.keys.size()) bounds.hi = curve.keys[index + 1].time;
    // A hand-edited or legacy project can hold keys that are not sorted, so
    // never hand std::clamp an inverted range.
    if (bounds.lo > bounds.hi) std::swap(bounds.lo, bounds.hi);
    return bounds;
}

void normalizeCurve(Param *curve) {
    if (!curve) return;
    std::stable_sort(curve->keys.begin(), curve->keys.end(),
                     [](const Keyframe &a, const Keyframe &b) { return a.time < b.time; });
    for (Keyframe &key : curve->keys) {
        if (!std::isfinite(key.time)) key.time = 0.0;
        key.time = std::clamp(key.time, 0.0, 1.0);
        if (!std::isfinite(key.value)) key.value = 0.0f;
        key.value = std::clamp(key.value, 0.0f, 1.0f);
        key.easing = normalizeCurveEasing(key.easing);
    }
}

Color colorFromHsv(float h, float s, float v, float a) {
    h = h - std::floor(h);
    s = std::clamp(s, 0.0f, 1.0f);
    v = std::clamp(v, 0.0f, 1.0f);
    const float i = std::floor(h * 6.0f);
    const float f = h * 6.0f - i;
    const float p = v * (1.0f - s);
    const float q = v * (1.0f - f * s);
    const float t = v * (1.0f - (1.0f - f) * s);
    float r = 0, g = 0, b = 0;
    switch (static_cast<int>(i) % 6) {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
    }
    return Color{static_cast<unsigned char>(std::lround(r * 255.0f)),
                 static_cast<unsigned char>(std::lround(g * 255.0f)),
                 static_cast<unsigned char>(std::lround(b * 255.0f)),
                 static_cast<unsigned char>(std::lround(std::clamp(a, 0.0f, 1.0f) * 255.0f))};
}

Color paramColorAt(const Param &param) { return param.color; }

BiquadCoefficients biquadCoefficients(int mode, double cutoffHz, double q, double sampleRate) {
    BiquadCoefficients coefficients;
    if (sampleRate <= 0.0 || cutoffHz <= 0.0 || q <= 0.0) return coefficients;
    const double nyquist = sampleRate * 0.5;
    const double frequency = std::clamp(cutoffHz, 0.0001, nyquist * 0.98);
    const double w0 = 2.0 * 3.14159265358979323846 * frequency / sampleRate;
    const double cosw = std::cos(w0);
    const double sinw = std::sin(w0);
    const double alpha = sinw / (2.0 * q);

    double b0 = 1.0, b1 = 0.0, b2 = 0.0;
    switch (mode) {
        case 1:  // high pass
            b0 = (1.0 + cosw) * 0.5;
            b1 = -(1.0 + cosw);
            b2 = (1.0 + cosw) * 0.5;
            break;
        case 2:  // band pass (constant skirt gain, peak gain = Q)
            b0 = alpha;
            b1 = 0.0;
            b2 = -alpha;
            break;
        default:  // low pass
            b0 = (1.0 - cosw) * 0.5;
            b1 = 1.0 - cosw;
            b2 = (1.0 - cosw) * 0.5;
            break;
    }
    const double a0 = 1.0 + alpha;
    const double a1 = -2.0 * cosw;
    const double a2 = 1.0 - alpha;

    coefficients.b0 = b0 / a0;
    coefficients.b1 = b1 / a0;
    coefficients.b2 = b2 / a0;
    coefficients.a1 = a1 / a0;
    coefficients.a2 = a2 / a0;
    coefficients.valid = true;
    return coefficients;
}

double biquadMagnitudeDb(const BiquadCoefficients &coefficients, double freqHz, double sampleRate) {
    if (!coefficients.valid || sampleRate <= 0.0) return 0.0;
    const double w = 2.0 * 3.14159265358979323846 * std::max(0.0, freqHz) / sampleRate;
    const double cos1 = std::cos(w), sin1 = std::sin(w);
    const double cos2 = std::cos(2.0 * w), sin2 = std::sin(2.0 * w);
    const double numeratorReal = coefficients.b0 + coefficients.b1 * cos1 + coefficients.b2 * cos2;
    const double numeratorImag = -(coefficients.b1 * sin1 + coefficients.b2 * sin2);
    const double denominatorReal = 1.0 + coefficients.a1 * cos1 + coefficients.a2 * cos2;
    const double denominatorImag = -(coefficients.a1 * sin1 + coefficients.a2 * sin2);
    const double numerator = std::sqrt(numeratorReal * numeratorReal + numeratorImag * numeratorImag);
    const double denominator =
        std::sqrt(denominatorReal * denominatorReal + denominatorImag * denominatorImag);
    if (denominator < 1e-12) return 0.0;
    return 20.0 * std::log10(std::max(1e-9, numerator / denominator));
}

void colorToHsv(Color color, float *h, float *s, float *v) {
    const float r = color.r / 255.0f;
    const float g = color.g / 255.0f;
    const float b = color.b / 255.0f;
    const float maxValue = std::max({r, g, b});
    const float minValue = std::min({r, g, b});
    const float delta = maxValue - minValue;

    float hue = 0.0f;
    if (delta > 1e-6f) {
        if (maxValue == r) {
            hue = std::fmod((g - b) / delta, 6.0f);
        } else if (maxValue == g) {
            hue = (b - r) / delta + 2.0f;
        } else {
            hue = (r - g) / delta + 4.0f;
        }
        hue /= 6.0f;
        if (hue < 0.0f) hue += 1.0f;
    }
    if (h) *h = hue;
    if (s) *s = maxValue > 1e-6f ? delta / maxValue : 0.0f;
    if (v) *v = maxValue;
}

}  // namespace pf
