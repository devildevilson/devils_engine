#version 450

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2D plan_image;
layout(set = 0, binding = 2, rgba16f) uniform writeonly image2D profile_image;

struct Plot {
  vec4 points; // Own position xy, selected mark zw.
  vec4 navigation; // Ordered angle, preview angle, selected depth, pulse radius.
  vec4 indicators; // Course ready, engines powered, depth confirmed, autopilot active.
  vec4 autopilot; // Actual goal xy, marker anchor zw (clipped to the pane for distant goals).
};

layout(std430, set = 0, binding = 0) readonly buffer SonarData {
  vec4 display;
  Plot plots[2];
  uint echoes[];
} sonar;

const int cells_per_axis = 128;
const vec3 phosphor = vec3(0.43, 0.90, 0.53);
const vec3 amber = vec3(0.94, 0.52, 0.18);
const vec3 autopilot_blue = vec3(0.25, 0.67, 1.0);

float stroke(const float distance, const float width, const float pixel) {
  return 1.0 - smoothstep(width - 0.5 * pixel, width + 0.5 * pixel, distance);
}

float segment(const vec2 uv, const vec2 start, const vec2 end) {
  const vec2 edge = end - start;
  const float t = clamp(dot(uv - start, edge) / dot(edge, edge), 0.0, 1.0);
  return distance(uv, start + edge * t);
}

vec2 bearing(const float angle) {
  return vec2(sin(angle), -cos(angle));
}

vec3 returns(const vec2 uv, const uint view, const float pixel) {
  const ivec2 cell = ivec2(uv * cells_per_axis);
  vec3 light = vec3(0.0);
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      const ivec2 index = cell + ivec2(x, y);
      if (any(lessThan(index, ivec2(0))) || any(greaterThanEqual(index, ivec2(cells_per_axis)))) continue;
      const uint value = sonar.echoes[view * cells_per_axis * cells_per_axis + index.y * cells_per_axis + index.x];
      if (value == 0u) continue;
      const vec2 fraction = vec2(value & 255u, (value >> 8) & 255u) / 256.0;
      const vec2 centre = (vec2(index) + fraction) / cells_per_axis;
      const float radius = distance(uv, centre) / pixel;
      const float strength = float(value >> 24) / 255.0;
      const vec3 tint = (value & 65536u) == 0u ? phosphor : vec3(0.28, 0.75, 0.89);
      light += tint * strength * (0.84 * stroke(radius, 1.55, 1.0) + 0.32 * exp(-radius * radius * 0.22));
    }
  }
  return light;
}

void main() {
  if (sonar.display.x == 0.0) return;
  const uint view = gl_GlobalInvocationID.z;
  const ivec2 xy = ivec2(gl_GlobalInvocationID.xy);
  const vec2 size = vec2(imageSize(plan_image));
  const float pixel = 1.0 / size.x;
  const vec2 uv = (vec2(xy) + 0.5) / size;
  const Plot plot = sonar.plots[view];
  const vec2 origin = plot.points.xy;
  const vec2 local = uv - origin;
  const float radius = length(local);
  const vec2 grid = abs(fract(uv * 8.0 + 0.5) - 0.5) / 8.0;
  vec3 color = vec3(0.003, 0.017, 0.012);
  color += vec3(0.010, 0.033, 0.020) * stroke(min(grid.x, grid.y), 0.55 * pixel, pixel);
  color += vec3(0.020, 0.070, 0.043) * stroke(min(abs(local.x), abs(local.y)), 0.75 * pixel, pixel);
  if (plot.navigation.w >= 0.0) {
    const float distance_to_wave = abs(radius - plot.navigation.w) / pixel;
    color += phosphor * 0.23 * exp(-distance_to_wave * 0.24) * max(0.14, 1.0 - plot.navigation.w * 0.72);
  }
  color += returns(uv, view, pixel);

  if (view == 0u) {
    const vec2 course = origin + 0.19 * bearing(plot.navigation.x);
    color = mix(color, plot.indicators.y > 0.0 ? amber : phosphor * 0.53,
                stroke(segment(uv, origin, course), 1.25 * pixel, pixel));
    const float preview = plot.navigation.y;
    if (abs(preview) < 4.0 && abs(preview) > 0.01) {
      const vec3 draft = plot.indicators.x > 0.0 ? amber : phosphor;
      const vec2 axis = bearing(preview);
      const float along = dot(local, axis);
      const float angle = atan(local.x, -local.y);
      float line_distance = 1.0;
      if (along >= 0.0 && along <= 0.23 && fract(along / 0.034) < 0.57)
        line_distance = abs(dot(local, vec2(axis.y, -axis.x)));
      if (angle * preview >= 0.0 && abs(angle) <= abs(preview) && fract(abs(angle) / 0.21) < 0.60)
        line_distance = min(line_distance, abs(radius - 0.145));
      color = mix(color, draft, stroke(line_distance, 1.05 * pixel, pixel));
    }
  } else if (plot.navigation.z >= 0.0 && plot.navigation.z <= 1.0) {
    color = mix(color, amber * 0.64, stroke(abs(uv.y - plot.navigation.z), 0.9 * pixel, pixel));
  }

  const vec2 bow = origin + (view == 0u ? vec2(0.0, -0.038) : vec2(0.038, 0.0));
  const float own = min(radius - 1.5 * pixel, segment(uv, origin, bow));
  color = mix(color, phosphor, stroke(own, 1.2 * pixel, pixel));

  const vec2 mark = plot.points.zw;
  if (all(greaterThanEqual(mark, vec2(0.0))) && all(lessThanEqual(mark, vec2(1.0)))) {
    const float cross = min(segment(uv, mark - vec2(0.011, 0), mark + vec2(0.011, 0)),
                            segment(uv, mark - vec2(0, 0.011), mark + vec2(0, 0.011)));
    color = mix(color, amber * (plot.indicators.z > 0.0 ? 1.0 : 0.55), stroke(cross, 1.1 * pixel, pixel));
  }

  if (plot.indicators.w > 0.0) {
    const vec2 goal = plot.autopilot.xy;
    const vec2 anchor = plot.autopilot.zw;
    const vec2 difference = abs(uv - anchor);
    float glyph = abs(difference.x + difference.y - 0.019) * 0.7071;
    if (any(notEqual(goal, anchor))) {
      const vec2 direction = normalize(goal - anchor);
      const vec2 tail = anchor - 0.025 * direction;
      const vec2 wing = vec2(-direction.y, direction.x) * 0.010;
      glyph = min(segment(uv, anchor, tail + wing), segment(uv, anchor, tail - wing));
    }
    color = mix(color, autopilot_blue, stroke(glyph, 1.25 * pixel, pixel));
  }

  const vec2 edge = abs(uv * 2.0 - 1.0);
  color *= (1.0 - 0.30 * dot(edge, edge)) * (xy.y % 2 == 0 ? 1.0 : 0.94);
  const float shoulder = 0.018 + 0.027 * edge.x * edge.x;
  const float reflection = exp(-abs(uv.y - shoulder) * 95.0) * (1.0 - smoothstep(0.35, 1.0, edge.x));
  color += vec3(0.016, 0.025, 0.018) * reflection;
  const float corner = length(max(edge - vec2(0.91), vec2(0)));
  color = mix(color, vec3(0.004, 0.008, 0.005), smoothstep(0.087, 0.093, corner));
  const vec4 texel = vec4(color, 1.0);
  if (view == 0u) imageStore(plan_image, xy, texel);
  else imageStore(profile_image, xy, texel);
}
