void main() {
    vec2 uv = pfUv();
    float value = abs(pfWave(uv.x)) + pfSpectrum(uv.x) + uBass + uMid +
                  uTreble + uLevel + uOnset + uBeat;
    value = clamp(value, 0.0, 1.0);
    finalColor = vec4(value, value, value, 1.0);
}
