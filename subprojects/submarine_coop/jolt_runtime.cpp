#include "jolt_runtime.h"

#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/RegisterTypes.h>

#include "devils_engine/utils/error.h"

namespace submarine_coop {

jolt_runtime::jolt_runtime() {
  if (JPH::Factory::sInstance != nullptr)
    devils_engine::utils::error{}("submarine_coop: a Jolt factory already exists");
  JPH::RegisterDefaultAllocator();
  JPH::Factory::sInstance = new JPH::Factory;
  JPH::RegisterTypes();
}

jolt_runtime::~jolt_runtime() {
  JPH::UnregisterTypes();
  delete JPH::Factory::sInstance;
  JPH::Factory::sInstance = nullptr;
}

}
