#include "session_tape.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <limits>

#include "devils_engine/aesthetics/serialization.h"
#include "devils_engine/utils/crc32c.h"
#include "devils_engine/utils/error.h"
#include "devils_engine/utils/serialization.h"

namespace submarine_coop {

namespace {

namespace serial = devils_engine::utils::serial;
using devils_engine::originator::chunk_key;
using devils_engine::utils::error;

constexpr std::array<char, 8> magic{'S', 'U', 'B', 'T', 'A', 'P', 'E', '\0'};
constexpr uint32_t format = 1;
constexpr uint8_t tick_tag = 1;
constexpr uint8_t window_tag = 2;
// Every tick's state is hashed, so the tick a replay names is the first one that differs
// (submarine_coop_world_verify prints what a hash costs).
constexpr uint32_t default_hash_interval = 1;

// A field added to the tick's input or to a command must be written here too: these sizes stop the build until it is.
static_assert(sizeof(interior::actor_input) == 40, "actor_input changed: record the new field in session_tape.cpp");
static_assert(sizeof(interior::command) == 32, "command changed: record the new field in session_tape.cpp");

enum input_flag : uint16_t {
  crouch = 1 << 0, jump = 1 << 1, rise = 1 << 2, fall = 1 << 3, use = 1 << 4, leave = 1 << 5, primary = 1 << 6,
  primary_held = 1 << 7, repair = 1 << 8, aim_held = 1 << 9, optic_back = 1 << 10,
};
constexpr uint16_t known_flags = (1 << 11) - 1;

void write_key(serial::writer& out, const chunk_key& key) {
  out.u64(uint64_t(key.x));
  out.u64(uint64_t(key.y));
  out.u64(uint64_t(key.z));
}

chunk_key read_key(serial::reader& in) {
  chunk_key key;
  key.x = int64_t(in.u64());
  key.y = int64_t(in.u64());
  key.z = int64_t(in.u64());
  return key;
}

void write_input(serial::writer& out, const interior::actor_input& input) {
  out.f32(input.forward);
  out.f32(input.right);
  out.f32(input.turn_delta);
  out.f32(input.pitch_delta);
  out.f32(input.cursor_delta.x);
  out.f32(input.cursor_delta.y);
  uint16_t flags = 0;
  const auto set = [&flags](const bool value, const input_flag flag) { if (value) flags |= flag; };
  set(input.crouch, crouch);
  set(input.jump, jump);
  set(input.rise, rise);
  set(input.fall, fall);
  set(input.use, use);
  set(input.leave, leave);
  set(input.primary, primary);
  set(input.primary_held, primary_held);
  set(input.repair, repair);
  set(input.aim_held, aim_held);
  set(input.optic_back, optic_back);
  out.u16(flags);
}

interior::actor_input read_input(serial::reader& in, bool& damaged) {
  interior::actor_input input;
  input.forward = in.f32();
  input.right = in.f32();
  input.turn_delta = in.f32();
  input.pitch_delta = in.f32();
  input.cursor_delta.x = in.f32();
  input.cursor_delta.y = in.f32();
  const auto flags = in.u16();
  if ((flags & ~known_flags) != 0) damaged = true;
  input.crouch = flags & crouch;
  input.jump = flags & jump;
  input.rise = flags & rise;
  input.fall = flags & fall;
  input.use = flags & use;
  input.leave = flags & leave;
  input.primary = flags & primary;
  input.primary_held = flags & primary_held;
  input.repair = flags & repair;
  input.aim_held = flags & aim_held;
  input.optic_back = flags & optic_back;
  return input;
}

void write_header(serial::writer& out, const session_header& header) {
  out.raw(magic.data(), magic.size());
  out.u32(format);
  out.u64(header.seed);
  out.u32(uint32_t(header.boat.size()));
  out.raw(header.boat.data(), header.boat.size());
  out.u8(header.dock_approach ? 1 : 0);
  write_key(out, header.start.position.key);
  out.f64(header.start.position.position.x);
  out.f64(header.start.position.position.y);
  out.f64(header.start.position.position.z);
  out.f32(header.start.heading);
  out.u32(uint32_t(header.horizontal_radius));
  out.u32(uint32_t(header.vertical_radius));
  out.u32(header.hash_interval);
  out.raw(header.content.data(), header.content.size());
}

void write_file_content(devils_engine::utils::SHA256& digest, const std::filesystem::path& root, const std::string& label) {
  std::vector<std::filesystem::path> files;
  if (std::filesystem::is_directory(root)) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
      if (entry.is_regular_file()) files.push_back(entry.path());
    }
  }
  if (files.empty()) error{}("submarine_coop session content: the folder '{}' ({}) has no files", root.string(), label);
  std::ranges::sort(files, {}, [&root](const std::filesystem::path& file) { return file.lexically_relative(root).generic_string(); });
  digest.update(label.data(), label.size());
  std::vector<char> bytes;
  for (const auto& file : files) {
    const auto relative = file.lexically_relative(root).generic_string();
    std::ifstream in(file, std::ios::binary);
    if (!in) error{}("submarine_coop session content: unable to read '{}'", file.string());
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    const uint64_t sizes[] = {relative.size(), bytes.size()};
    digest.update(sizes, sizeof(sizes));
    digest.update(relative.data(), relative.size());
    digest.update(bytes.data(), bytes.size());
  }
}

}

devils_engine::utils::digest session_content(const std::filesystem::path& boat_set) {
  devils_engine::utils::SHA256 digest;
  write_file_content(digest, boat_set.parent_path(), "boat");
  write_file_content(digest, SUBMARINE_CABIN_RESOURCES, "cabin");
  write_file_content(digest, SUBMARINE_WORLD_RESOURCES, "world");
  return digest.finalize();
}

uint32_t session_hash(const voyage& trip) {
  auto bytes = devils_engine::aesthetics::serial::dump_world(&trip.ecs);
  serial::writer out(bytes);
  const auto& hull = trip.boat.hull();
  write_key(out, hull.position.key);
  out.f64(hull.position.position.x);
  out.f64(hull.position.position.y);
  out.f64(hull.position.position.z);
  for (const float value : {hull.rotation.w, hull.rotation.x, hull.rotation.y, hull.rotation.z, hull.linear_velocity.x,
                            hull.linear_velocity.y, hull.linear_velocity.z, hull.angular_velocity.x, hull.angular_velocity.y,
                            hull.angular_velocity.z}) {
    out.f32(value);
  }
  out.u64(hull.tick);
  out.u8(trip.boat.walker() ? 1 : 0);
  if (const auto& walker = trip.boat.walker()) {
    write_key(out, walker->feet.key);
    out.f64(walker->feet.position.x);
    out.f64(walker->feet.position.y);
    out.f64(walker->feet.position.z);
    for (const float value : {walker->heading, walker->pitch, walker->velocity.x, walker->velocity.y, walker->velocity.z}) {
      out.f32(value);
    }
  }
  return devils_engine::utils::crc32c(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

std::string boat_name(const std::filesystem::path& boat_set) {
  const auto relative = std::filesystem::absolute(boat_set).lexically_normal().lexically_relative(
    std::filesystem::path(SUBMARINE_BOATS).lexically_normal());
  if (relative.empty() || *relative.begin() == "..") return boat_set.generic_string();
  return relative.generic_string();
}

std::filesystem::path boat_path(const std::string_view name) {
  const std::filesystem::path path(name);
  return path.is_absolute() ? path : std::filesystem::path(SUBMARINE_BOATS) / path;
}

session_recorder::session_recorder(const std::filesystem::path& path, const session_header& header)
    : path_(path), hash_interval_(header.hash_interval == 0 ? default_hash_interval : header.hash_interval) {
  file_ = std::fopen(path.string().c_str(), "wb");
  if (file_ == nullptr) error{}("submarine_coop session: unable to create the recording '{}'", path.string());
  auto written = header;
  written.hash_interval = hash_interval_;
  serial::writer out(buffer_);
  write_header(out, written);
  write();
}

session_recorder::~session_recorder() {
  if (file_ != nullptr) std::fclose(file_);
}

void session_recorder::write() {
  if (std::fwrite(buffer_.data(), 1, buffer_.size(), file_) != buffer_.size() || std::fflush(file_) != 0)
    error{}("submarine_coop session: unable to write the recording '{}' at tick {}", path_.string(), ticks_);
  buffer_.clear();
}

void session_recorder::tick(const voyage& trip, const interior::actor_input& input, const uint8_t view) {
  serial::writer out(buffer_);
  out.u8(tick_tag);
  write_input(out, input);
  out.u8(view);
  const auto& commands = trip.commands();
  out.u32(uint32_t(commands.size()));
  for (const auto& order : commands) {
    out.u8(uint8_t(order.station));
    out.u8(uint8_t(order.what));
    out.u32(uint32_t(order.index));
    out.f64(order.value.x);
    out.f64(order.value.y);
    out.f64(order.value.z);
  }
  const auto& published = trip.boat.published();
  out.u32(uint32_t(published.size()));
  for (const auto& key : published) write_key(out, key);
  const bool hashed = ticks_ % hash_interval_ == 0;
  out.u8(hashed ? 1 : 0);
  if (hashed) out.u32(session_hash(trip));
  ++ticks_;
  write();
}

void session_recorder::window_moved() {
  if (ticks_ == 0) error{}("submarine_coop session: the collision window moved before the first tick of '{}'", path_.string());
  serial::writer out(buffer_);
  out.u8(window_tag);
  write();
}

session_tape::session_tape(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) error{}("submarine_coop session: unable to open the recording '{}'", path.string());
  const std::vector<char> chars{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  const std::span bytes(reinterpret_cast<const std::byte*>(chars.data()), chars.size());
  serial::reader in(bytes, {std::numeric_limits<size_t>::max(), 128});

  std::array<char, 8> mark{};
  const auto head = in.take(mark.size());
  if (in.good()) std::memcpy(mark.data(), head.data(), mark.size());
  if (!in.good() || mark != magic) error{}("submarine_coop session: '{}' is not a recording", path.string());
  if (const auto version = in.u32(); version != format)
    error{}("submarine_coop session: '{}' has format {}, this build reads {}", path.string(), version, format);
  header_.seed = in.u64();
  const auto name = in.take(in.u32());
  header_.boat.assign(reinterpret_cast<const char*>(name.data()), name.size());
  header_.dock_approach = in.u8() != 0;
  header_.start.position.key = read_key(in);
  header_.start.position.position.x = in.f64();
  header_.start.position.position.y = in.f64();
  header_.start.position.position.z = in.f64();
  header_.start.heading = in.f32();
  header_.horizontal_radius = int32_t(in.u32());
  header_.vertical_radius = int32_t(in.u32());
  header_.hash_interval = in.u32();
  const auto content = in.take(header_.content.size());
  if (in.good()) std::memcpy(header_.content.data(), content.data(), content.size());
  if (!in.good() || header_.hash_interval == 0 || header_.horizontal_radius <= 0 || header_.vertical_radius <= 0)
    error{}("submarine_coop session: the header of '{}' is damaged", path.string());

  // Ticks to the end of the file. A process that stopped while writing leaves a tick cut short: the ticks before it play.
  while (in.position() < bytes.size()) {
    const auto at = in.position();
    const auto tag = in.u8();
    if (tag == window_tag) {
      if (ticks_.empty()) error{}("submarine_coop session: '{}' moves the window before its first tick", path.string());
      ticks_.back().window_moved = true;
      continue;
    }
    if (tag != tick_tag) error{}("submarine_coop session: '{}' has an unknown record {} at byte {}", path.string(), tag, at);
    tick_record record;
    bool damaged = false;
    record.input = read_input(in, damaged);
    record.view = in.u8();
    const auto commands = in.u32();
    for (uint32_t i = 0; i < commands && in.good(); ++i) {
      interior::command order;
      order.station = interior::station_id(in.u8());
      order.what = interior::verb(in.u8());
      order.index = int32_t(in.u32());
      order.value.x = in.f64();
      order.value.y = in.f64();
      order.value.z = in.f64();
      record.commands.push_back(order);
    }
    const auto published = in.u32();
    for (uint32_t i = 0; i < published && in.good(); ++i) record.published.push_back(read_key(in));
    const auto hashed = in.u8();
    damaged |= hashed > 1;
    if (hashed == 1) record.hash = in.u32();
    if (damaged && in.good()) error{}("submarine_coop session: '{}' has a damaged tick at byte {}", path.string(), at);
    if (!in.good()) {
      truncated_ = true;
      break;
    }
    ticks_.push_back(std::move(record));
  }
}

session_replay::session_replay(const session_tape& tape) : tape_(tape) {}

const tick_record* session_replay::last() const noexcept {
  return next_ == 0 ? nullptr : &tape_.ticks()[next_ - 1];
}

replay_step session_replay::step(voyage& trip) {
  if (next_ == tape_.ticks().size()) return replay_step::finished;
  const auto& record = tape_.ticks()[next_];
  if (!trip.boat.delivered(record.published)) return replay_step::waiting;
  trip.boat.script_publication(record.published);
  trip.tick(record.input, &record.commands);
  if (record.hash) {
    ++compared_;
    if (!divergence_ && session_hash(trip) != *record.hash) divergence_ = next_;
  }
  ++next_;
  if (!record.window_moved) return replay_step::ran;
  trip.boat.move_window();
  return replay_step::window_moved;
}

}
