#include "devils_engine/kinesis/jolt_minimal.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>

namespace devils_engine::kinesis::jolt_detail {

void retain(const JPH::Shape* object) noexcept { object->AddRef(); }
void release(const JPH::Shape* object) noexcept { object->Release(); }
void retain(const JPH::RagdollSettings* object) noexcept { object->AddRef(); }
void release(const JPH::RagdollSettings* object) noexcept { object->Release(); }
void retain(const JPH::CharacterVirtual* object) noexcept { object->AddRef(); }
void release(const JPH::CharacterVirtual* object) noexcept { object->Release(); }

}
