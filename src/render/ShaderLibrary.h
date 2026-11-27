// GLSL fragment shader loading/compilation with a shared preamble.
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "core/Port.h"
#include "raylib.h"

namespace pf {

// One PulseForge input a shader asks for, discovered by scanning its source.
struct ShaderInput {
    std::string name;     // user-facing port label
    std::string uniform;  // stable binding identity, e.g. "uUser[3]" or "analysis"
    PortType type = PortType::Scalar;
    bool hasRange = false;
    float minValue = 0.0f;
    float maxValue = 1.0f;
    float defaultValue = 0.0f;
    float step = 0.0f;
    std::string colorDefault;  // optional "#RRGGBB" / "#RRGGBBAA"
};

// Shaders are looked up either as a file path (absolute, project-relative or
// searched in the asset directories) or as "builtin:<name>".
class ShaderLibrary {
public:
    ~ShaderLibrary();

    void reset();

    // Returns a compiled shader or nullptr, filling `error` on failure.
    Shader *get(const std::string &reference, std::string *error = nullptr);
    Shader *builtin(const std::string &name);

    // Recompiles shaders whose file changed on disk (used by the editor).
    int reloadChanged();

    void setSearchPaths(const std::vector<std::string> &paths);
    const std::vector<std::string> &searchPaths() const { return searchPaths_; }
    std::string resolve(const std::string &reference) const;

    const std::string &lastError() const { return lastError_; }

    // Reads a shader's source (file or built-in body). @pf-port metadata is
    // preferred; scanInputs remains the compatibility fallback.
    bool readSource(const std::string &reference, std::string *source,
                    std::string *error = nullptr) const;
    bool describeInputs(const std::string &reference, std::vector<ShaderInput> *inputs,
                        std::string *error = nullptr, bool *usesFeedback = nullptr) const;

    static const char *vertexSource();
    static std::string preamble();
    static std::vector<std::string> builtinNames();
    // Visual effects only: the composite helpers (blend, postfx) are used
    // internally by their own blocks and are not offered as presets.
    static std::vector<std::string> effectNames();
    // Legacy fallback: scans executable GLSL body text for PulseForge uniforms.
    static std::vector<ShaderInput> scanInputs(const std::string &source);
    static bool isBuiltinReference(const std::string &reference);
    static std::string builtinNameFromReference(const std::string &reference);

private:
    struct Entry {
        Shader shader{};
        std::string resolvedPath;
        long long mtime = 0;
        bool valid = false;
        std::string error;
    };

    static bool compile(const std::string &reference, const std::string &source, Entry &entry);
    static long long fileMtime(const std::string &path);
    static unsigned long long hashString(const std::string &text);

    std::unordered_map<std::string, Entry> entries_;
    std::vector<std::string> searchPaths_;
    std::string lastError_;
};

}  // namespace pf
