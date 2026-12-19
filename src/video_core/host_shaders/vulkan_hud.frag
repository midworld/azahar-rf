// Licensed under GPLv2 or any later version
#version 450
layout(location = 0) in vec2 pixel;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 0, std430) readonly buffer HudPixels { uint rgba[]; };
layout(push_constant, std140) uniform HudInfo {
    mat4 modelview_matrix;
    vec4 screen_area;
    vec4 image_size;
    int first;
    int stride;
};
void main() {
    ivec2 pos = clamp(ivec2(pixel), ivec2(0), ivec2(stride - 1, int(image_size.y) - 1));
    color = unpackUnorm4x8(rgba[first + pos.y * stride + pos.x]);
}
