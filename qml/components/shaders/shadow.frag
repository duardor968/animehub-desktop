#version 440

// The shadow of a sheet with rounded corners, the same as Qt's RectangularShadow, and of one with
// its top right corner turned down: there it follows the bend. Compiled to shadow.frag.qsb:
// qsb --glsl "300 es,330" --hlsl 50 --msl 20 -o shadow.frag.qsb shadow.frag
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float blur;
    float radius;
    float fold;    // the sides of the corner that is turned down, and the radius it bends with
    float bend;
    float begins;  // where the box does, from the left of the sheet
    vec2 size;     // the sheet
    vec4 color;    // premultiplied
};

void main() {
    // The box is the sheet with `blur` more at each side, or the right of it.
    vec2 at = vec2(mix(begins, size.x + blur, qt_TexCoord0.x), mix(-blur, size.y + blur, qt_TexCoord0.y)) - 0.5 * size;
    float inwards = 0.8 * blur + 1.0; // it begins to fade under the sheet
    float curve = clamp(radius - 0.75 * blur, 0.0, max(0.5 * min(size.x, size.y) - 0.75 * blur, 0.0));
    float outside = length(max(abs(at) - size * 0.5 + inwards + curve, 0.0)) - curve;
    if (fold > 0.0) {
        float past = dot(at - vec2(size.x, -size.y) * 0.5, vec2(0.70710678, -0.70710678))
                     + fold * 0.70710678 - bend;
        outside = length(vec2(max(outside, 0.0), max(past + inwards, 0.0) * min(fold / 16.0, 1.0)));
    }
    float strength = 1.0 - smoothstep(0.0, 2.1 * blur + 1.0, outside);
    // Where only its right side is drawn it comes in softly, not with a cut.
    float whole = begins > -blur ? smoothstep(0.0, radius, at.x + 0.5 * size.x - begins) : 1.0;
    fragColor = color * qt_Opacity * strength * strength * whole;
}
