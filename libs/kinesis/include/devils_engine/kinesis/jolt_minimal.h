#pragma once

#include <cstdint>
#include <utility>

// Минимум Jolt для публичных заголовков kinesis, как vulkan_minimal.h у painter: заранее
// объявленные классы и своя ссылка со счётчиком. Сам Jolt подключают только исходники kinesis
// и потребители, которые работают с ним напрямую (они линкуют Jolt::Jolt сами и берут
// переходы из `kinesis/jolt/`).
namespace JPH {
class BodyFilter;
class BodyInterface;
class CharacterVirtual;
class JobSystem;
class PhysicsSystem;
class RagdollSettings;
class Shape;
class TempAllocator;
}

namespace devils_engine::kinesis {

// Объектный слой Jolt (OBJECT_LAYER_BITS 16 в корневом CMakeLists). Номер слоя — его место в
// таблице `world_desc::layers`.
using object_layer = uint16_t;

// Счётчик ссылок объектов Jolt без заголовков Jolt: тела функций в kinesis.
namespace jolt_detail {
void retain(const JPH::Shape* object) noexcept;
void release(const JPH::Shape* object) noexcept;
void retain(const JPH::RagdollSettings* object) noexcept;
void release(const JPH::RagdollSettings* object) noexcept;
void retain(const JPH::CharacterVirtual* object) noexcept;
void release(const JPH::CharacterVirtual* object) noexcept;
}

// Владеющая ссылка на объект Jolt со встроенным счётчиком, как JPH::Ref/RefConst. Из
// JPH::Ref берут указатель (`ref(jolt.GetPtr())`), обратно — `get()`.
template <class T>
class ref {
public:
  ref() noexcept = default;
  ref(T* object) noexcept : object_(object) { if (object_ != nullptr) jolt_detail::retain(object_); }
  ref(const ref& other) noexcept : ref(other.object_) {}
  ref(ref&& other) noexcept : object_(std::exchange(other.object_, nullptr)) {}
  ~ref() { if (object_ != nullptr) jolt_detail::release(object_); }

  ref& operator=(const ref& other) noexcept {
    ref copy(other);
    std::swap(object_, copy.object_);
    return *this;
  }
  ref& operator=(ref&& other) noexcept {
    ref moved(std::move(other));
    std::swap(object_, moved.object_);
    return *this;
  }

  T* get() const noexcept { return object_; }
  T* operator->() const noexcept { return object_; }
  T& operator*() const noexcept { return *object_; }
  explicit operator bool() const noexcept { return object_ != nullptr; }

private:
  T* object_ = nullptr;
};

using shape_ref = ref<const JPH::Shape>;

}
