#version 440

// The speed of the last minutes: AnimeHub's own as a line with its light under it, JDownloader's
// over that one, and the limit. The same cubics as SpeedLine. Compiled with
//   qsb --glsl "300 es,330" --hlsl 50 --msl 20 -c -o speed.frag.qsb speed.frag
layout(location = 0) in vec4 at;
layout(location = 1) flat in vec4 vSpan;
layout(location = 2) flat in vec4 vTotal;
layout(location = 3) flat in vec4 vNative;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 matrix;
    vec4 box;
    vec4 motion;
    vec4 look;
    vec4 light;
    vec4 tone;
    vec4 second;
    vec4 limitTone;
};

float settled(float knot) { return smoothstep(0.0, motion.w, motion.x - knot); }

// The value and its slope at a time of this stretch.
vec2 valueAt(vec4 ends, float time) {
    float span = vSpan.y - vSpan.x;
    float share = clamp((time - vSpan.x) / span, 0.0, 1.0);
    float from = ends.y * settled(vSpan.x) * span;
    float to = ends.w * settled(vSpan.y) * span;
    float c = 3.0 * (ends.z - ends.x) - 2.0 * from - to;
    float d = 2.0 * (ends.x - ends.z) + from + to;
    return vec2(max(0.0, ends.x + share * (from + share * (c + share * d))),
                (from + share * (2.0 * c + share * 3.0 * d)) / span);
}

// How far this pixel is from the curve, across it: more than 0 under it.
float under(vec4 ends, float foot) {
    float low = (vSpan.x - at.x) * motion.y;
    float high = (vSpan.y - at.x) * motion.y;
    float aside = 0.0;
    float drop = 0.0;
    float slope = 0.0;
    float here = 0.0;
    float past = 0.0;
    for (int turn = 0; turn < 3; ++turn) {
        vec2 value = valueAt(ends, at.x + aside / motion.y);
        drop = at.z - (foot - value.x * motion.z);
        slope = -value.y * motion.z / motion.y;
        if (turn == 0)
            here = drop;
        if (turn < 2) {
            float wanted = aside + (slope * drop - aside) / (1.0 + slope * slope);
            aside = clamp(wanted, max(low, -6.0), min(high, 6.0));
            past = abs(wanted - aside);
        }
    }
    // A stretch does not go on straight past its end.
    float away = max(abs(drop + slope * aside) / sqrt(1.0 + slope * slope), (past - 0.5) * 2.0);
    return here < 0.0 ? -away : away;
}

vec4 over(vec4 under, vec3 colour, float strength) {
    return vec4(colour * strength, strength) + under * (1.0 - strength);
}
float stroke(float away, float width) {
    return clamp((width / 2.0 - abs(away)) / box.z + 0.5, 0.0, 1.0);
}

void main() {
    float x = at.y;
    float y = at.z;
    float presence = look.y > 0.0 ? smoothstep(0.0, 1.0, (x - look.x) / look.y) : step(look.x, x);
    if (presence <= 0.0 || x > box.x)
        discard;

    vec4 colour = vec4(0.0);
    if (at.w > 0.5) {
        float dash = clamp((2.5 - abs(mod(x, 9.0) - 2.5)) / box.z + 0.5, 0.0, 1.0);
        colour = over(colour, limitTone.rgb, limitTone.a * dash * stroke(y - light.z, 1.4));
    } else {
        float foot = box.y - look.w / 2.0;
        float own = under(vNative, foot);
        float all = under(vTotal, foot);
        float ownTop = foot - min(valueAt(vNative, at.x).x, valueAt(vTotal, at.x).x) * motion.z;
        float allTop = foot - valueAt(vTotal, at.x).x * motion.z;
        // Only where the other one adds something: elsewhere it would run over the line below.
        float added = clamp((ownTop - allTop) / 3.0, 0.0, 1.0);

        // The light is measured straight down, not across the line: it goes on the same from one
        // stretch to the next. The body is denser the higher it goes, and comes to nothing at the
        // foot: the page goes on.
        float up = clamp((foot - y) / max(1.0, foot - look.z), 0.0, 1.0);
        float ground = smoothstep(0.0, 14.0, foot - y);
        float lit = (light.x * (0.16 + 0.84 * up) + light.y * exp(-max(y - ownTop, 0.0) / 11.0)) * ground;
        float inOwn = clamp(own / box.z + 0.5, 0.0, 1.0);
        float inAll = clamp(all / box.z + 0.5, 0.0, 1.0);
        float depth = clamp((ownTop - y) / max(1.0, ownTop - allTop), 0.0, 1.0);
        float lent = (light.x * 0.62 * mix(0.7, 1.0, depth) + light.y * 0.5 * exp(-max(y - allTop, 0.0) / 11.0))
                   * smoothstep(0.0, 4.0, foot - y);
        colour = over(colour, second.rgb, second.a * min(1.0, lent) * inAll * (1.0 - inOwn) * added);
        colour = over(colour, tone.rgb, tone.a * min(1.0, lit) * inOwn);
        // What the line itself sheds upwards.
        float shed = light.y * 0.7 * exp(-max(ownTop - y, 0.0) / 5.0) * (1.0 - inOwn) * smoothstep(0.0, 6.0, foot - ownTop);
        colour = over(colour, tone.rgb, tone.a * shed);
        colour = over(colour, second.rgb, second.a * stroke(all, look.w * 0.85) * added);
        colour = over(colour, tone.rgb, tone.a * stroke(own, look.w));

        if (vSpan.z > 0.5)
            presence *= smoothstep(0.0, 1.5, at.x - vSpan.x);
        if (vSpan.w > 0.5)
            presence *= smoothstep(0.0, 1.5, vSpan.y - at.x);
    }
    fragColor = colour * (presence * box.w);
}
