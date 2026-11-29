#version 450

layout(location = 0) in vec4 texcoord;
layout(location = 1) in vec4 instance_offset;

layout(set = 0, binding = 0, std140) uniform CameraData {
  mat4 view_projection;
  vec4 eye;
} camera;

struct Vertex { vec4 position; vec4 normal_material; };
layout(set = 0, binding = 1, std430) readonly buffer DeformedVertices {
  Vertex values[];
} vertices;

layout(location = 0) out vec3 position;
layout(location = 1) out vec3 normal;
layout(location = 2) flat out uint material_index;
layout(location = 3) out vec2 uv;

void main() {
  Vertex vertex = vertices.values[gl_VertexIndex];
  position = vertex.position.xyz + instance_offset.xyz;
  normal = vertex.normal_material.xyz;
  material_index = uint(vertex.normal_material.w);
  uv = texcoord.xy;
  gl_Position = camera.view_projection * vec4(position, 1.0);
}
