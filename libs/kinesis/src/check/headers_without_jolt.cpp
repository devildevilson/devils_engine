// Сборка публичных заголовков kinesis без путей Jolt (см. CMakeLists.txt). Переходники
// kinesis/jolt/ сюда не входят: они подключают Jolt намеренно.
#include "devils_engine/kinesis/bodies.h"
#include "devils_engine/kinesis/character.h"
#include "devils_engine/kinesis/jobs.h"
#include "devils_engine/kinesis/jolt_minimal.h"
#include "devils_engine/kinesis/prototype_doll.h"
#include "devils_engine/kinesis/runtime.h"
#include "devils_engine/kinesis/world.h"

#ifdef JPH_VERSION_ID
#error "a public kinesis header included Jolt"
#endif
