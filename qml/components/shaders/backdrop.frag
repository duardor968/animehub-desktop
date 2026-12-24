#version 440

// A picture cropped to its box that comes in and goes out sideways without an edge. Compiled as
// picture.frag.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float fadeLeft;  // how much of the width each side takes to dissolve; 0, none
    float fadeRight;
    vec4 crop;       // the part of the texture on view: origin and size, 0..1
};
layout(binding = 1) uniform sampler2D source;

void main() {
    float x = qt_TexCoord0.x;
    float presence = (fadeLeft > 0.0 ? smoothstep(0.0, fadeLeft, x) : 1.0)
                   * (fadeRight > 0.0 ? smoothstep(0.0, fadeRight, 1.0 - x) : 1.0);
    fragColor = texture(source, crop.xy + qt_TexCoord0 * crop.zw) * presence * qt_Opacity;
}
