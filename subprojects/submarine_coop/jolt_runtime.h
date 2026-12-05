#pragma once

namespace submarine_coop {

// One owner per process, alive until its worlds and shape workers have retired.
class jolt_runtime {
public:
  jolt_runtime();
  ~jolt_runtime();
  jolt_runtime(const jolt_runtime&) = delete;
  jolt_runtime& operator=(const jolt_runtime&) = delete;
};

}
