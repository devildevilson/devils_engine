#version 450
#include <utils/shared.h>

layout(location = 0) in vec2 in_uv;
layout(location = 1) in vec4 in_color;
layout(location = 2) in float in_fade;
layout(location = 0) out vec4 frag_color;

layout(set = 2, binding = 0) uniform texture2D font_textures[16];
layout(set = 2, binding = 1) uniform sampler font_sampler[1];
layout(set = 3, binding = 0) uniform sampler2D sonar_plan;
layout(set = 3, binding = 1) uniform sampler2D sonar_profile;

layout(push_constant) uniform UiPushBlock {
  uint texture_id;
  uint payload[6];
} pc;

#define FONT(index) sampler2D(font_textures[clamp((index), 0u, 15u)], font_sampler[0])

void main() {
  const uint index = tex_index_of(pc.texture_id);
  const uint mode = tex_type_of(pc.texture_id);
  frag_color = in_color;
  if (mode == ui_draw_msdf) {
    const vec2 unit_range = vec2(4.0) / vec2(textureSize(FONT(index), 0));
    const float pixel_range = max(0.5 * dot(unit_range, vec2(1.0) / fwidth(in_uv)), 1.0);
    const vec3 texel = texture(FONT(index), in_uv).rgb;
    frag_color.a *= clamp(pixel_range * (median3(texel.r, texel.g, texel.b) - 0.5) + 0.5, 0.0, 1.0);
  } else if (mode == ui_draw_image) {
    frag_color *= index == 0u ? texture(sonar_plan, in_uv) : texture(sonar_profile, in_uv);
  }
  frag_color.a *= in_fade;
  if (frag_color.a <= 1.0 / 255.0) discard;
}
