#pragma once

#include <Jolt/Jolt.h>
#include <Jolt/Math/Quat.h>
#include <Jolt/Math/Vec3.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace devils_engine::phy05 {

using JPH::Quat;
using JPH::Vec3;

inline constexpr float tick_seconds = 1.0f / 60;
inline constexpr uint8_t last_damage_stage = 3;

enum class region : uint8_t { unassigned = 252, upper_access, outside };
enum class passage : uint8_t {};
enum class patch : uint8_t {};
enum class door_kind : uint8_t { door, inner_hatch, outer_hatch };
enum class axis : uint8_t { x, y, z };
enum class device : uint8_t { reactor, relay, local, pump, dock, dive_cycle, optics, light, head, count };
enum class action : uint8_t { use, damage, repair };
enum class target_kind : uint8_t { door, hull, device };

struct target {
  target_kind kind;
  uint8_t index;
};

struct box {
  Vec3 centre;
  Vec3 half;
  uint32_t rgb;
  Quat rotation = Quat::sIdentity();
  bool roof = false;
};

struct doorway {
  std::string id, name;
  door_kind kind;
  region a;
  region b;
  Vec3 centre;
  float width;
  float clearance;
  axis normal;
  bool open_at_start = false;
  std::optional<passage> interlock;
  std::optional<region> require_dry;
  std::optional<region> require_filled;
  bool require_dock = false;
  bool require_draining = false;

  box shutter() const;
};

using shell_face = std::array<Vec3, 4>;
using triangle = std::array<Vec3, 3>;

struct bounds {
  Vec3 min, max;
  bool contains(Vec3 point) const;
};

struct volume_mesh {
  bounds extents;
  std::vector<triangle> faces;
  std::vector<float> water_volume;
  float capacity;

  bool contains(Vec3 point) const;
  float depth_at(float volume) const;
  float volume_at(float depth) const;
  std::vector<Vec3> section(float y) const;
};

struct compartment {
  std::string id, name;
  float x_min, x_max, z_min, z_max;
  float floor, top;
  uint32_t color;
  bool in_hull = true;
  bool service = false;
  std::optional<volume_mesh> mesh;

  float area() const { return (x_max - x_min) * (z_max - z_min); }
  float volume_at(float depth) const { return mesh ? mesh->volume_at(depth) : area() * depth; }
  float depth_at(float volume) const { return mesh ? mesh->depth_at(volume) : volume / area(); }
};

struct floor_outline {
  region room;
  std::vector<Vec3> contour;
};

struct deck_plan {
  std::string id, name;
  float level;
  std::vector<floor_outline> rooms;
};

struct repair_access {
  size_t deck;
  Vec3 feet;
};

enum class aperture_kind : uint8_t { plating, glass };

struct aperture_stage {
  float width, height, inflow;
};

struct damage_aperture {
  aperture_kind kind;
  box inset;
  float inward_x;
  std::array<aperture_stage, last_damage_stage + 1> stages;
  // Neighbours along -Z, +Z, -Y, +Y. An absent neighbour is a fixed rim.
  std::array<std::optional<patch>, 4> neighbours{};

  std::vector<box> solid(uint8_t stage) const;
};

struct hull_patch {
  std::string id, name;
  region owner;
  box panel;
  std::optional<repair_access> access;
  uint8_t initial_damage = 0;
  std::optional<damage_aperture> aperture;
};

struct medium_zone {
  bounds area;
  region medium;
};

struct equipment {
  std::string name;
  box model;
  bool collision;
  bool initial_fault = false;
  std::optional<repair_access> access;
};

struct indicator {
  Vec3 centre;
  device source;
};

struct lock_cycle {
  region chamber;
  passage inner, outer;
  float rate;
};

struct pump_outlet {
  region source;
  float rate;
};

struct boat_layout {
  std::string name;
  float radius, parallel_half_length, section_z, lower_floor, section_wall, section_headroom, outer_water;
  Vec3 fairing_scale, spawn, cargo_spawn;
  std::optional<bounds> ladder, pool;
  float ladder_stop;
  std::vector<shell_face> shell;
  std::optional<bounds> imported_shell;
  std::vector<box> fixtures;
  std::vector<compartment> compartments;
  std::vector<doorway> passages;
  std::vector<hull_patch> patches;
  std::vector<deck_plan> decks;
  std::vector<medium_zone> media;
  std::vector<bounds> reserved;
  std::array<std::optional<equipment>, size_t(device::count)> devices;
  std::vector<indicator> indicators;
  std::vector<device> pump_power, optic_power;
  std::optional<lock_cycle> wet_lock, dock_lock;
  std::optional<pump_outlet> pump;

  float shell_radius(float z) const;
  float beam_at(float z, float y) const;
  region locate(Vec3 position) const;
  region region_index(std::string_view id) const;
  passage passage_index(std::string_view id) const;
  patch patch_index(std::string_view id) const;
  std::string_view region_name(region where) const;
  std::string_view name_of(target item) const;
};

boat_layout parse_layout(std::string_view tavl, std::string_view source);
std::string read_layout_source(std::string_view path = {});
void print_layout_report(const boat_layout& layout);
void verify_layout(const boat_layout& layout);

struct controls {
  Vec3 motion = Vec3::sZero();
  bool crouch = false;
};

struct runtime {
  runtime();
  ~runtime();
  runtime(const runtime&) = delete;
  runtime& operator=(const runtime&) = delete;
};

class lab {
public:
  explicit lab(const boat_layout& layout);
  ~lab();

  void step(const controls& input = {});
  bool operated(target item, action operation);
  std::optional<target> aim(Vec3 eye, Vec3 direction) const;
  void set_optic_heading(float heading);

  std::span<const box> fixtures() const;
  Vec3 feet() const;
  Vec3 eye() const;
  box cargo() const;
  box hull_marker(patch which) const;
  box device_marker(device which) const;
  bool crouched() const;
  bool grounded() const;
  bool immersed() const;
  bool on_ladder() const;
  region location() const;
  bool opened(passage which) const;
  bool docked() const;
  bool filling() const;
  bool running(device which) const;
  bool needs_repair(device which) const;
  bool optic_ready() const;
  bool light() const;
  float optic_heading() const;
  Vec3 optic_pivot() const;
  float level(region where) const;
  uint8_t damage(patch which) const;
  float inflow(patch which) const;
  uint64_t tick() const;

private:
  struct world;
  std::unique_ptr<world> data;
};

}
