#version 450

layout(set = 0, binding = 0, std140) uniform CameraData {
  mat4 view_projection;
  vec4 eye;
} camera;

struct Material {
  vec4 color_roughness;
  vec4 emissive_metallic;
  ivec4 images;
  vec4 parameters;
};

layout(set = 0, binding = 2, std430) readonly buffer MaterialData {
  Material values[];
} materials;
layout(set = 1, binding = 0) uniform texture2D images[16];
layout(set = 1, binding = 1) uniform sampler texture_sampler[1];

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) flat in uint material_index;
layout(location = 3) in vec2 uv;
layout(location = 0) out vec4 color;

vec4 sample_map(int index, vec2 dx, vec2 dy) {
  // Constant descriptor indices also work without nonuniform descriptor indexing.
#define SAMPLE(i) case i: return textureGrad(sampler2D(images[i], texture_sampler[0]), uv, dx, dy)
  switch (index) {
    SAMPLE(0); SAMPLE(1); SAMPLE(2); SAMPLE(3);
    SAMPLE(4); SAMPLE(5); SAMPLE(6); SAMPLE(7);
    SAMPLE(8); SAMPLE(9); SAMPLE(10); SAMPLE(11);
    SAMPLE(12); SAMPLE(13); SAMPLE(14); SAMPLE(15);
    default: return vec4(1.0);
  }
#undef SAMPLE
}

vec3 srgb_to_linear(vec3 c) {
  return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), greaterThan(c, vec3(0.04045)));
}

void main() {
  Material material = materials.values[material_index];
  vec2 dx = dFdx(uv);
  vec2 dy = dFdy(uv);
  vec3 px = dFdx(position);
  vec3 py = dFdy(position);
  vec3 base = material.color_roughness.rgb * srgb_to_linear(sample_map(material.images.x, dx, dy).rgb);
  vec3 mr = sample_map(material.images.y, dx, dy).rgb;
  float roughness = clamp(material.color_roughness.w * mr.g, 0.05, 1.0);
  float metallic = clamp(material.emissive_metallic.w * mr.b, 0.0, 1.0);
  vec3 emissive = material.emissive_metallic.rgb * srgb_to_linear(sample_map(material.images.w, dx, dy).rgb);
  vec3 v = normalize(camera.eye.xyz - position);
  vec3 n = normalize(normal);
  float det = dx.x * dy.y - dx.y * dy.x;
  if (material.images.z >= 0 && abs(det) > 1e-10) {
    vec3 t = (px * dy.y - py * dx.y) * sign(det);
    vec3 b = (py * dx.x - px * dy.x) * sign(det);
    t = normalize(t - n * dot(t, n));
    b = cross(n, t) * sign(dot(cross(n, t), b));
    vec3 mapped = 2.0 * sample_map(material.images.z, dx, dy).xyz - 1.0;
    mapped.xy *= material.parameters.x;
    n = normalize(mat3(t, b, n) * mapped);
  }
  if (dot(n, v) < 0.0) n = -n;
  vec3 l = normalize(vec3(0.55, 0.85, 0.65));
  vec3 fill = normalize(vec3(-0.65, 0.15, -0.6));
  vec3 h = normalize(l + v);
  float diffuse = 0.30 + 0.70 * max(dot(n, l), 0.0) + 0.32 * max(dot(n, fill), 0.0);
  float specular = pow(max(dot(n, h), 0.0), mix(120.0, 5.0, roughness)) * max(dot(n, l), 0.0);
  vec3 reflection = mix(vec3(0.04), base, metallic);
  vec3 linear = base * (1.0 - 0.65 * metallic) * diffuse + reflection * specular + emissive * 0.5;
  color = vec4(pow(clamp(linear, 0.0, 1.0), vec3(1.0 / 2.2)), 1.0);
}
