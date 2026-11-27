// @pf-ports v1
// @pf-port {"name":"Image","type":"image","binding":"uPrev"}
// @pf-port {"name":"Mask","type":"image","binding":"uInput2"}
// @pf-port {"name":"Audio analysis","type":"analysis","binding":"analysis"}
// @pf-port {"name":"Drive","type":"scalar","binding":"uUser[0]","min":0.25,"max":3,"default":1.25,"step":0.05}
// @pf-port {"name":"Tint","type":"color","binding":"uColorA","default":"#102030FF"}
// @pf-port {"name":"Motion","type":"vec2","binding":"uVector2"}
// @pf-port {"name":"Direction","type":"vec3","binding":"uVector3"}
// @pf-port {"name":"Weights","type":"vec4","binding":"uVector4"}
// @pf-port {"name":"Transform","type":"matrix","binding":"uMatrix"}
// @pf-port {"name":"Glow","type":"color","binding":"uColorC","default":"#405060FF"}

void main() {
    float drive = uUser[0];
    float audio = pfSpectrum(pfUv().x);
    vec2 uv = pfUv() + uVector2 * 0.01;
    vec3 colour = pfPrev(uv).rgb + pfInput2(uv).rgb;
    colour += uVector3 * uVector4.w * uMatrix[0][0];
    colour += uColorA.rgb * (drive + audio) * 0.25;
    colour += uColorC.rgb * 0.1;
    finalColor = vec4(colour, 1.0);
}
