#version 450

layout(location = 0) in vec4 texcoord;
layout(location = 1) in vec4 instance_offset;

layout(set = 0, binding = 0, std140) uniform CameraData {
  mat4 view_projection;
  vec4 eye;
} camera;

struct Vertex { vec4 position; vec4 normal_material; };
layout(set = 0, binding = 1, std430) readonly buffer PoseData {
  vec4 values[];
} pose;

struct SkinVertex { Vertex base; uvec4 joints; vec4 weights; uvec4 motion; };
layout(set = 0, binding = 3, std430) readonly buffer SkinVertices {
  SkinVertex values[];
} vertices;

struct MorphDelta { vec4 position; vec4 normal; };
layout(set = 0, binding = 4, std430) readonly buffer MorphDeltas {
  MorphDelta values[];
} deltas;

layout(location = 0) out vec3 position;
layout(location = 1) out vec3 normal;
layout(location = 2) flat out uint material_index;
layout(location = 3) out vec2 uv;

Vertex skin_vertex(uint index) {
  SkinVertex input_vertex = vertices.values[index];
  vec4 rest_position = input_vertex.base.position;
  vec3 rest_normal = input_vertex.base.normal_material.xyz;
  for (uint i = 0u; i < input_vertex.motion.z; ++i) {
    uint weight_index = input_vertex.motion.w + i;
    float weight = pose.values[weight_index / 4u][weight_index % 4u];
    if (weight == 0.0) continue;
    MorphDelta delta = deltas.values[input_vertex.motion.y + i];
    rest_position.xyz += delta.position.xyz * weight;
    rest_normal += delta.normal.xyz * weight;
  }

  vec4 skinned_position = vec4(0.0);
  vec3 skinned_normal = vec3(0.0);
  for (uint i = 0u; i < 4u; ++i) {
    float weight = input_vertex.weights[i];
    if (weight == 0.0) continue;
    uint joint = input_vertex.motion.x + input_vertex.joints[i] * 7u;
    mat4 transform = mat4(pose.values[joint], pose.values[joint + 1u],
                          pose.values[joint + 2u], pose.values[joint + 3u]);
    mat3 normal_transform = mat3(pose.values[joint + 4u].xyz, pose.values[joint + 5u].xyz,
                                 pose.values[joint + 6u].xyz);
    skinned_position += (transform * rest_position) * weight;
    skinned_normal += (normal_transform * rest_normal) * weight;
  }
  return Vertex(skinned_position, vec4(skinned_normal, input_vertex.base.normal_material.w));
}

void main() {
  uint index = uint(gl_VertexIndex);
  Vertex vertex;
  if (instance_offset.w != 0.0) vertex = skin_vertex(index);
  else vertex = Vertex(pose.values[index * 2u], pose.values[index * 2u + 1u]);
  position = vertex.position.xyz + instance_offset.xyz;
  normal = vertex.normal_material.xyz;
  material_index = uint(vertex.normal_material.w);
  uv = texcoord.xy;
  gl_Position = camera.view_projection * vec4(position, 1.0);
}
