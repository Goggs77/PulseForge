void main() {
    vec4 previous = pfFeedback(pfUv());
    finalColor = vec4(previous.rgb, 1.0);
}
