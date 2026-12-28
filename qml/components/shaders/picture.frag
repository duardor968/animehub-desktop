#version 440

// A picture cropped to its box, with rounded corners, a shade over it and a hairline around it:
// one draw, without the offscreen layers of a mask. Its top right corner can be turned down, and
// then the whole sheet is this one draw: what is left of the picture, the bend, its back with the
// mark on it and the shadow it leaves. Compiled to picture.frag.qsb, which is what the app loads:
// qsb --glsl "300 es,330" --hlsl 50 --msl 20 -o picture.frag.qsb picture.frag
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float shade;   // black over the picture, 0..1
    float pixel;   // one device pixel, in the box's units
    float shown;   // how much of the picture has come, 0..1
    vec2 size;     // the box
    vec4 crop;     // the part of the texture on view: origin and size, 0..1
    vec4 radii;    // top left, top right, bottom right, bottom left
    vec4 edge;     // the hairline's colour, premultiplied
    float strength; // of the picture itself, 0..1: its corner turned down is always whole
    float fold;    // the sides of the corner that is turned down; 0, none
    float bend;    // the radius it bends with
    float mark;    // the check on its back, 0..1
    float dash;    // 1, a dash in its place
    vec4 blank;    // the sheet where there is no picture
    vec4 back;     // the back of the sheet
    vec4 ink;      // of the check
    vec4 rim;      // around the back, premultiplied
    float relief;  // 1, lit as paper; 0, flat, for high contrast
};
layout(binding = 1) uniform sampler2D source;

const float kPi = 3.14159265;
const vec2 kOut = vec2(0.70710678, -0.70710678); // to the corner

// How far a point is out of the sheet, laid flat; from its centre.
float sheet(vec2 at) {
    float radius = at.x < 0.0 ? (at.y < 0.0 ? radii.x : radii.w) : (at.y < 0.0 ? radii.y : radii.z);
    vec2 corner = abs(at) - size * 0.5 + radius;
    return length(max(corner, 0.0)) + min(max(corner.x, corner.y), 0.0) - radius;
}
float inside(float distance) {
    return clamp(0.5 - distance / pixel, 0.0, 1.0);
}
float line(float distance) {
    return clamp((distance + pixel) / pixel + 0.5, 0.0, 1.0);
}
float segment(vec2 at, vec2 from, vec2 to) {
    vec2 along = to - from;
    return length(at - from - along * clamp(dot(at - from, along) / dot(along, along), 0.0, 1.0));
}

void main() {
    vec2 at = (qt_TexCoord0 - 0.5) * size;
    vec2 across = dFdx(qt_TexCoord0) * crop.zw;
    vec2 down = dFdy(qt_TexCoord0) * crop.zw;

    // Along the diagonal to the corner, from where the sheet begins to bend. What is past the bend
    // comes back over the picture, so each point there has up to two of the sheet's: `bent` ones.
    float reach = fold * 0.70710678;
    float past = fold > 0.0 ? dot(at - vec2(size.x, -size.y) * 0.5, kOut) + reach : -1.0;
    float lean = past > 0.0 ? asin(min(past / max(bend, 0.001), 1.0)) : 0.0;

    vec2 front = at + kOut * (past > 0.0 ? bend * lean - past : 0.0);
    float distance = sheet(front);
    vec4 colour = textureGrad(source, crop.xy + (front / size + 0.5) * crop.zw, across, down);
    colour.rgb *= 1.0 - shade;
    colour = mix(blank, colour, shown);
    colour = mix(colour, edge + colour * (1.0 - edge.a), line(distance));

    if (fold <= 0.0) {
        fragColor = colour * inside(distance) * strength * qt_Opacity;
        return;
    }

    // Its shadow on the picture: softer and further the more there is turned down.
    float rise = smoothstep(0.0, 26.0, fold);
    vec2 thrown = at - vec2(-0.045, 0.075) * fold;
    float thrownPast = dot(thrown - vec2(size.x, -size.y) * 0.5, kOut) + reach;
    float under = max(sheet(thrown + kOut * (kPi * bend - 2.0 * thrownPast)), thrownPast);
    float soft = 1.5 + 0.17 * fold;
    colour.rgb *= 1.0 - 0.46 * relief * rise * (1.0 - smoothstep(-soft * 0.4, soft, under));
    colour *= inside(distance) * strength;

    // The back of the sheet: over the bend, then flat over the picture.
    float over = past > 0.0 ? bend * (kPi - lean) : kPi * bend - past;
    float turned = sheet(at + kOut * (over - past));
    float tall = max(reach - kPi * bend, 0.001); // from the bend to the tip
    float far = clamp(-past / tall, 0.0, 1.0);
    // The light falls along the bend; the sheet springs up a little from there to its tip.
    float light = 1.0 - relief * (0.13 * smoothstep(0.0, 1.0, far)
                                  + 0.26 * pow(clamp(past / max(bend, 0.001), 0.0, 1.0), 2.0));
    float gleam = exp(-pow((past + bend * 0.9) / (bend * 1.1 + 0.6), 2.0));
    vec3 paper = mix(back.rgb * light, vec3(1.0), 0.30 * relief * gleam * rise);
    // The check, in the middle of what is seen of it.
    float wide = tall * 0.60;
    vec2 middle = (at - vec2(size.x, -size.y) * 0.5 + kOut * (reach + tall * 0.40)) / wide;
    float check = min(segment(middle, vec2(-0.40, 0.02), vec2(-0.11, 0.31)),
                      segment(middle, vec2(-0.11, 0.31), vec2(0.42, -0.26)));
    check = mix(check, segment(middle, vec2(-0.36, 0.02), vec2(0.36, 0.02)), dash) * wide;
    paper = mix(paper, ink.rgb, mark * inside(check - max(0.052 * wide, 0.5 * pixel)));
    paper = mix(paper, rim.rgb + paper * (1.0 - rim.a), line(max(turned, past - bend)));

    float covers = inside(turned);
    colour = vec4(paper, 1.0) * covers + colour * (1.0 - covers);
    fragColor = colour * inside(past - bend) * qt_Opacity;
}
