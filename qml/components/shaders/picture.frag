#version 440

// A picture cropped to its box, with rounded corners, a shade over it and a hairline around it:
// one draw, without the offscreen layers of a mask. Compiled to picture.frag.qsb, which is what the
// app loads: qsb --glsl "300 es,330" --hlsl 50 --msl 20 -o picture.frag.qsb picture.frag
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float shade;   // black over the picture, 0..1
    float pixel;   // one device pixel, in the box's units
    vec2 size;     // the box
    vec4 crop;     // the part of the texture on view: origin and size, 0..1
    vec4 radii;    // top left, top right, bottom right, bottom left
    vec4 edge;     // the hairline's colour, premultiplied
};
layout(binding = 1) uniform sampler2D source;

void main() {
    vec2 at = (qt_TexCoord0 - 0.5) * size;
    float radius = at.x < 0.0 ? (at.y < 0.0 ? radii.x : radii.w) : (at.y < 0.0 ? radii.y : radii.z);
    vec2 corner = abs(at) - size * 0.5 + radius;
    float distance = length(max(corner, 0.0)) + min(max(corner.x, corner.y), 0.0) - radius;

    vec4 colour = texture(source, crop.xy + qt_TexCoord0 * crop.zw);
    colour.rgb *= 1.0 - shade;
    float line = clamp((distance + pixel) / pixel + 0.5, 0.0, 1.0);
    colour = mix(colour, edge + colour * (1.0 - edge.a), line);
    fragColor = colour * clamp(0.5 - distance / pixel, 0.0, 1.0) * qt_Opacity;
}
