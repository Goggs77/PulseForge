void main() {
    float value = clamp(uBass + uMid + uTreble + uLevel + uOnset + uBeat, 0.0, 1.0);
    finalColor = vec4(value, value, value, 1.0);
}
