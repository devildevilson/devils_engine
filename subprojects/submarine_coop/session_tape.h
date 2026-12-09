#pragma once

// A recorded session (решения автора 2026-12-09, docs/SUBMARINE_COOP_SHIP.md P6): what each tick took from outside the
// simulation — the crew member's input, the post commands as the console handed them over and the world's events (the
// chunks whose collision the tick published and the moves of the collision window) — and the hash of the session's
// state every few ticks. A replay feeds the same ticks into a new voyage of the same start: a tick waits until its
// chunks have arrived, so the streamer's timing does not leak into the state, and the first tick whose hash differs is
// named. The tape also keeps the files the state depends on (session_content): with other content it still plays, and
// a differing hash is then expected.

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "devils_engine/utils/sha256cpp.h"

#include "voyage.h"

namespace submarine_coop {

struct session_header {
  uint64_t seed = 0;
  // The boat set's TAVL, relative to the boats folder (SUBMARINE_BOATS) when it lies there.
  std::string boat;
  bool dock_approach = false;
  launch_site start;
  int32_t horizontal_radius = 0;
  int32_t vertical_radius = 0;
  uint32_t hash_interval = 1;
  devils_engine::utils::digest content{};
};

struct tick_record {
  interior::actor_input input;
  std::vector<interior::command> commands;
  std::vector<devils_engine::originator::chunk_key> published;
  // The collision window moved after this tick.
  bool window_moved = false;
  // Presentation only: the view the recording showed (main.cpp's viewpoint).
  uint8_t view = 0;
  std::optional<uint32_t> hash;
};

// The files the session's state depends on: the boat set's folder, the cabin module and GN09's generator. Every file's
// path inside its folder and its bytes, in the order of the paths. An empty folder is a critical error: it would match
// any other empty folder.
devils_engine::utils::digest session_content(const std::filesystem::path& boat_set);
// The state of the session after a tick: the ECS world's bytes, the hull and the walker in the outpost.
uint32_t session_hash(const voyage&);
std::string boat_name(const std::filesystem::path& boat_set);
std::filesystem::path boat_path(std::string_view name);

// Writes the tape as the session goes: each tick reaches the file before the next one, so a session that stops on a
// critical error keeps its ticks up to it.
class session_recorder {
public:
  session_recorder(const std::filesystem::path&, const session_header&);
  ~session_recorder();
  session_recorder(const session_recorder&) = delete;
  session_recorder& operator=(const session_recorder&) = delete;

  // After voyage::tick: the input it took, its commands and published chunks, and the hash on the header's interval.
  void tick(const voyage&, const interior::actor_input&, uint8_t view);
  // After the tick that came before: the collision window moved (simulation::move_window changed the centre).
  void window_moved();
  uint64_t ticks() const noexcept { return ticks_; }

private:
  void write();

  std::filesystem::path path_;
  std::FILE* file_ = nullptr;
  std::vector<std::byte> buffer_;
  uint32_t hash_interval_ = 1;
  uint64_t ticks_ = 0;
};

class session_tape {
public:
  explicit session_tape(const std::filesystem::path&);
  const session_header& header() const noexcept { return header_; }
  std::span<const tick_record> ticks() const noexcept { return ticks_; }
  // The file ends inside a tick: the recording process stopped while writing it. The ticks before it play.
  bool truncated() const noexcept { return truncated_; }

private:
  session_header header_;
  std::vector<tick_record> ticks_;
  bool truncated_ = false;
};

enum class replay_step { ran, window_moved, waiting, finished };

// Plays a tape into a voyage built from its header. The owner of the frames gives the streamer the simulation's window
// centre (simulation::window_centre) and stops ticking in a frame after `window_moved`: the streamer must see each
// centre the recording saw.
class session_replay {
public:
  explicit session_replay(const session_tape&);
  replay_step step(voyage&);
  // The tick last played, or none before the first.
  const tick_record* last() const noexcept;
  size_t played() const noexcept { return next_; }
  size_t hashes_compared() const noexcept { return compared_; }
  // The first tick whose state hash differs from the recorded one.
  std::optional<size_t> divergence() const noexcept { return divergence_; }

private:
  const session_tape& tape_;
  size_t next_ = 0;
  size_t compared_ = 0;
  std::optional<size_t> divergence_;
};

}
