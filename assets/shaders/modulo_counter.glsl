// Modulo Counter renderer - the segmented counter ring as a standalone image.
// Modulus and current value are Scalar ports but are rounded before rendering.
// @pf-ports v1
// @pf-port {"name":"Background","type":"color","binding":"uColorA","default":"#0B1024FF"}
// @pf-port {"name":"Foreground","type":"color","binding":"uColorB","default":"#3A4668FF"}
// @pf-port {"name":"Current highlight","type":"color","binding":"uColorC","default":"#58E7FFFF"}
// @pf-port {"name":"Inner ring radius","type":"scalar","binding":"uUser[0]","min":0.05,"max":0.85,"default":0.32,"step":0.005}
// @pf-port {"name":"Ring thickness","type":"scalar","binding":"uUser[1]","min":0.01,"max":0.4,"default":0.12,"step":0.005}
// @pf-port {"name":"Polygon-ness","type":"scalar","binding":"uUser[2]","min":0,"max":1,"default":0,"step":0.01}
// @pf-port {"name":"Modulus","type":"scalar","binding":"uUser[3]","min":2,"max":64,"default":8,"step":1}
// @pf-port {"name":"Current value","type":"scalar","binding":"uUser[4]","min":0,"max":63,"default":0,"step":1}

const float MODULO_TAU = 6.28318530718;
const float MODULO_PI = 3.14159265359;

float moduloPolygonScale(float angle, float sides) {
    float sector = MODULO_TAU / sides;
    float centered = mod(angle + sector * 0.5, sector) - sector * 0.5;
    return cos(sector * 0.5) / max(cos(centered), 0.08);
}

void main() {
    int modulus = max(2, min(64, int(floor(uUser[3] + 0.5))));
    int current = int(floor(uUser[4] + 0.5));
    current %= modulus;
    if (current < 0) current += modulus;

    float aspect = max(1.0, uResolution.x) / max(1.0, uResolution.y);
    vec2 p = (pfUv() - 0.5) * vec2(aspect, 1.0);
    float angle = atan(p.x, -p.y);
    if (angle < 0.0) angle += MODULO_TAU;
    angle = mod(angle, MODULO_TAU);

    float sides = float(modulus);
    float polygon = moduloPolygonScale(angle, max(3.0, sides));
    float shapeScale = mix(1.0, polygon, clamp(uUser[2], 0.0, 1.0));
    float shapedRadius = length(p) / max(shapeScale, 0.001);

    float inner = clamp(uUser[0], 0.01, 0.99);
    float thickness = clamp(uUser[1], 0.001, 0.99);
    float outer = min(inner + thickness, 0.995);
    float aa = 1.5 / max(1.0, uResolution.y);
    float ring = smoothstep(inner - aa, inner + aa, shapedRadius) *
                 (1.0 - smoothstep(outer - aa, outer + aa, shapedRadius));

    float sectorPosition = angle / MODULO_TAU * sides;
    int sector = min(int(floor(sectorPosition)), modulus - 1);
    float within = fract(sectorPosition);
    float gapDistance = min(within, 1.0 - within) * MODULO_TAU / sides *
                        max(length(p), inner);
    float gapWidth = 1.5 / max(1.0, uResolution.y);
    float sectorMask = smoothstep(gapWidth, gapWidth + aa, gapDistance);
    float activeSector = sector == current ? 1.0 : 0.0;

    vec3 colour = uColorA.rgb;
    colour = mix(colour, uColorB.rgb,
                 ring * sectorMask * (1.0 - activeSector) * uColorB.a);
    colour = mix(colour, uColorC.rgb, ring * sectorMask * activeSector * uColorC.a);

    // Match the counter's soft halo around the highlighted segment.
    float glowOuter = outer + max(0.01, thickness * 0.6);
    float glow = smoothstep(outer - aa, outer + aa, shapedRadius) *
                 (1.0 - smoothstep(glowOuter - aa, glowOuter + aa, shapedRadius));
    colour = mix(colour, uColorC.rgb,
                 glow * sectorMask * activeSector * 0.28 * uColorC.a);
    finalColor = vec4(colour, 1.0);
}
