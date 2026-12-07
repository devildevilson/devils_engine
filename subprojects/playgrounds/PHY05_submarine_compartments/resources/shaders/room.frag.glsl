#version 450

layout(location = 0) in vec3 world_position;
layout(location = 1) in vec4 vertex_color;
layout(location = 0) out vec4 out_color;

void main() {
  vec3 color = vertex_color.rgb;
  // Решётка настила (a = 0.25): квадратные просветы 8 см с шагом 10 см в плоскости листа,
  // сквозь них видно, что под настилом.
  if (vertex_color.a > 0.2 && vertex_color.a < 0.3) {
    vec3 normal = abs(cross(dFdx(world_position), dFdy(world_position)));
    vec2 plane = normal.y >= max(normal.x, normal.z) ? world_position.xz :
                 normal.x >= normal.z ? world_position.yz : world_position.xy;
    vec2 cell = abs(fract(plane * 10.0) - 0.5);
    if (max(cell.x, cell.y) < 0.4) discard;
    out_color = vec4(color, 1.0);
    return;
  }
  if (vertex_color.a < 0.0) {
    out_color = vec4(color, -vertex_color.a);
    return;
  }
  if (vertex_color.a > 0.5) {
    vec2 grid = abs(fract(world_position.xz + 0.5) - 0.5);
    float line = 1.0 - smoothstep(0.012, 0.028, min(grid.x, grid.y));
    color *= mix(1.0, 0.63, line);
  }
  out_color = vec4(color, 1.0);
}
