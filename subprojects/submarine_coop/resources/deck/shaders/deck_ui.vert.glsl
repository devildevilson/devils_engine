#version 450

layout(location = 0) in vec2 in_position;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec4 in_color;
layout(location = 3) in uint in_panel;

layout(std140, set = 0, binding = 0) uniform Camera { mat4 view_projection; } camera;

struct Screen { vec4 origin; vec4 across; vec4 down; };
layout(std430, set = 1, binding = 0) readonly buffer Screens { Screen panels[]; };

layout(location = 0) out vec2 out_uv;
layout(location = 1) out vec4 out_color;
layout(location = 2) out float out_fade;

void main() {
  const Screen panel = panels[in_panel];
  if (panel.origin.w > 0.5) {
    const vec2 scale = vec2(panel.across.w, panel.down.w);
    gl_Position = vec4((in_position * 2.0 - 1.0) * scale, 1.0, 1.0);
  } else {
    const vec3 world = panel.origin.xyz + in_position.x * panel.across.xyz + in_position.y * panel.down.xyz;
    gl_Position = camera.view_projection * vec4(world, 1.0);
  }
  out_uv = in_uv;
  out_color = in_color;
  out_fade = 1.0;
}
