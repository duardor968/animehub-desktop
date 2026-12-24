#version 440

// SpeedCurve's vertices: a box as tall as the item for each stretch between two readings, placed by
// its time, and one more along the whole item for the limit. Compiled as speed.frag.
layout(location = 0) in vec3 place; // time, or share of the width; 0 the top, 1 the foot; 1 for the limit
layout(location = 1) in vec4 span;  // from, to; whether a hole opens it, and closes it
layout(location = 2) in vec4 total; // value and settled slope at each end
layout(location = 3) in vec4 native;

layout(location = 0) out vec4 at; // time, x, y; 1 for the limit
layout(location = 1) flat out vec4 vSpan;
layout(location = 2) flat out vec4 vTotal;
layout(location = 3) flat out vec4 vNative;

layout(std140, binding = 0) uniform buf {
    mat4 matrix;
    vec4 box;       // width, height, a pixel, opacity
    vec4 motion;    // time at the right edge, px per second, px per byte per second, interval
    vec4 look;      // where it starts to appear, how long it takes, room above, stroke
    vec4 light;     // body, glow, y of the limit (none under 0)
    vec4 tone;
    vec4 second;
    vec4 limitTone;
};

void main() {
    float x = place.z > 0.5 ? place.x * box.x : box.x - (motion.x - place.x) * motion.y;
    float y = place.y * box.y;
    at = vec4(place.x, x, y, place.z);
    vSpan = span;
    vTotal = total;
    vNative = native;
    gl_Position = matrix * vec4(x, y, 0.0, 1.0);
}
