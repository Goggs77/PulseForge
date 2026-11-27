// Bitcrush - samples a stable representative colour from each image cell.
// Pre-jitter moves each sample point before the colour reaches the output grid.
// Post-jitter then moves the coloured cells themselves, allowing them to overlap
// or leave opaque gaps. Freeze keeps both patterns still; otherwise they change
// in short, stable steps instead of every frame.
// @pf-ports v1
// @pf-port {"name":"Image","type":"image","binding":"uPrev"}
// @pf-port {"name":"Cell width","type":"scalar","binding":"uUser[0]","min":1,"max":128,"default":8,"step":1}
// @pf-port {"name":"Cell height","type":"scalar","binding":"uUser[1]","min":1,"max":128,"default":8,"step":1}
// @pf-port {"name":"Pre-jitter","type":"scalar","binding":"uUser[2]","min":0,"max":1,"default":0.35,"step":0.01}
// @pf-port {"name":"Freeze cells","type":"scalar","binding":"uUser[3]","min":0,"max":1,"default":1,"step":1}
// @pf-port {"name":"Wet / dry","type":"scalar","binding":"uUser[4]","min":0,"max":1,"default":1,"step":0.01}
// @pf-port {"name":"Random seed","type":"scalar","binding":"uUser[5]","min":0,"max":1,"default":0.37,"step":0.01}
// @pf-port {"name":"Post-jitter","type":"scalar","binding":"uUser[6]","min":0,"max":1,"default":0.15,"step":0.01}

// PCG32's XSH-RR output driven by the standard PCG LCG. Cell coordinates,
// the user seed and a stream id form the initial state. Separate streams keep
// pre-jitter and post-jitter offsets independent.
uint bitcrushPcg(inout uint state) {
    state = state * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float bitcrushRandom(vec2 cell, float seed, uint stream) {
    uvec2 cellBits = uvec2(ivec2(cell));
    uint state = cellBits.x * 0x9E3779B9u;
    state ^= cellBits.y * 0x85EBCA6Bu;
    state ^= floatBitsToUint(seed);
    state ^= stream * 0xC2B2AE35u;
    bitcrushPcg(state);
    return float(bitcrushPcg(state) >> 8u) * (1.0 / 16777216.0);
}

vec2 bitcrushRandom2(vec2 cell, float seed, uint stream) {
    return vec2(bitcrushRandom(cell, seed, stream),
                bitcrushRandom(cell, seed, stream + 1u));
}

vec3 bitcrushSample(vec2 cell, float seed, float preJitter, vec2 grid, vec2 resolution) {
    // Pre-jitter changes which part of the dry-image cell supplies its colour.
    vec2 random = bitcrushRandom2(cell, seed, 0u);
    vec2 offset = (random * 2.0 - 1.0) * clamp(preJitter, 0.0, 1.0);
    vec2 sampleUv = (cell + 0.5 + offset) / grid;
    vec2 edge = 0.5 / resolution;
    sampleUv = clamp(sampleUv, edge, 1.0 - edge);
    return pfPrev(sampleUv).rgb;
}

void main() {
    vec2 uv = pfUv();
    vec2 resolution = max(uResolution, vec2(2.0));
    vec2 cellSize = max(vec2(uUser[0], uUser[1]), vec2(1.0));
    vec2 grid = max(resolution / cellSize, vec2(1.0));
    vec2 baseCell = floor(uv * grid);

    // Freeze = 0 evolves the pattern at 12 stable steps per second. Freeze = 1
    // removes the time term so the same cells keep their representative colours.
    float freeze = step(0.5, uUser[3]);
    float timeSeed = mix(floor(uTime * 12.0), 0.0, freeze);
    float seed = uUser[5] * 97.0 + timeSeed * 19.0;
    float preJitter = uUser[2];
    float postJitter = clamp(uUser[6], 0.0, 1.0);
    vec3 wet = vec3(0.0);
    bool covered = false;

    if (postJitter < 0.0001) {
        wet = bitcrushSample(baseCell, seed, preJitter, grid, resolution);
        covered = true;
    } else {
        // A post-jittered cell can move by as much as one full cell, so inspect
        // the surrounding 5x5 grid. Overlaps are resolved by a stable row-major
        // top order; if no moved cell covers the pixel, the gap stays opaque black.
        int radius = postJitter > 0.5 ? 2 : 1;
        float topOrder = -1.0;
        for (int oy = -2; oy <= 2; ++oy) {
            for (int ox = -2; ox <= 2; ++ox) {
                if (abs(ox) > radius || abs(oy) > radius) continue;
                vec2 candidate = baseCell + vec2(float(ox), float(oy));
                if (candidate.x < 0.0 || candidate.y < 0.0 ||
                    candidate.x >= grid.x || candidate.y >= grid.y) {
                    continue;
                }
                vec2 random = bitcrushRandom2(candidate, seed, 2u);
                vec2 offset = (random * 2.0 - 1.0) * postJitter;
                vec2 centre = (candidate + 0.5 + offset) / grid;
                vec2 halfSize = 0.5 / grid;
                vec2 delta = abs(uv - centre);
                if (delta.x > halfSize.x || delta.y > halfSize.y) continue;

                float order = candidate.y * grid.x + candidate.x;
                if (order <= topOrder) continue;
                topOrder = order;
                wet = bitcrushSample(candidate, seed, preJitter, grid, resolution);
                covered = true;
            }
        }
    }

    if (!covered) {
        finalColor = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec3 dry = pfPrev(uv).rgb;
    float amount = clamp(uUser[4], 0.0, 1.0);
    finalColor = vec4(mix(dry, wet, amount), 1.0);
}
