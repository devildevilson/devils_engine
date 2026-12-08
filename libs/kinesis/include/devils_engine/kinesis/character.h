#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

#include "devils_engine/kinesis/jolt_minimal.h"

namespace devils_engine::kinesis {

class world;
class step_context;

// Капсула, стоящая на ногах: низ формы в начале координат, ось вдоль +Y, центр капсулы на
// высоте `centre`. Высоту центра передают явно: у составленной из роста и у составленной из
// радиуса и цилиндра разные последние биты. Неверные размеры — критическая ошибка.
shape_ref capsule_at_feet(float radius, float half_cylinder, float centre);

// Описание персонажа. Начало координат персонажа — точка под ногами, верх — +Y.
struct character_desc {
  // Имя для диагностик.
  std::string_view name;
  shape_ref shape;
  // Контакты ниже этой высоты над ногами держат персонажа: обычно радиус нижней полусферы.
  float support_height = 0;
  // Значения по умолчанию — значения Jolt.
  float padding = .02f;
  float mass = 70;
  float max_strength = 100;
  // Внутреннее тело: его видят запросы и динамика мира. Пусто — персонажа видит только он сам.
  shape_ref inner_shape;
  object_layer inner_layer = 0;
  // С чем сталкивается персонаж: фильтры мира для этого слоя. Пусто — со всеми слоями.
  std::optional<object_layer> layer;
  // Дополнительный фильтр тел. Живёт дольше персонажа, его состояние меняет владелец.
  const JPH::BodyFilter* body_filter = nullptr;
  uint64_t user_data = 0;
};

// CharacterVirtual в мире kinesis. Обёртка держит то, что у всех потребителей одинаково:
// создание с проверкой слота внутреннего тела, один набор фильтров на все запросы и scratch
// из step_context. Скорость, опора, присед, плавание и выбор ступеньки остаются потребителю:
// он работает с controller() напрямую.
//
// Создание сразу обновляет контакты при нулевой скорости. Кому важно направление движения при
// первом расчёте контактов, задаёт скорость и зовёт refresh ещё раз: контакты пересчитываются
// заново, прежние не копятся.
//
// Ведёт себя как ссылка на CharacterVirtual: пустой по умолчанию, перемещается, `->` достаёт CharacterVirtual.
// Присваивание нового персонажа сначала создаёт его, потом освобождает прежнего — номера тел
// те же, что у `ref = new CharacterVirtual`.
//
// Персонаж ссылается на мир и фильтр тел; мир должен пережить персонажа. Мир помнит своих
// персонажей и сдвигает их вместе с телами при смене начала координат.
class character {
public:
  character() = default;
  character(world& space, const character_desc& desc, const glm::vec3& feet, const glm::quat& rotation,
            step_context& context);
  ~character();
  character(character&& other) noexcept;
  character& operator=(character&& other) noexcept;
  character(const character&) = delete;
  character& operator=(const character&) = delete;

  explicit operator bool() const noexcept { return bool(controller_); }
  // Убрать персонажа и его внутреннее тело из мира.
  void reset() noexcept { *this = character(); }

  JPH::CharacterVirtual& controller() noexcept { return *controller_; }
  const JPH::CharacterVirtual& controller() const noexcept { return *controller_; }
  JPH::CharacterVirtual* operator->() noexcept { return controller_.get(); }
  const JPH::CharacterVirtual* operator->() const noexcept { return controller_.get(); }
  std::string_view name() const noexcept { return name_; }

  // Стоит на опоре, которая его держит (не на крутом склоне и не в воздухе).
  bool grounded() const noexcept;

  // Пересчитать контакты на месте, например после SetPosition.
  void refresh(step_context& context);
  // Шаг движения с текущей скоростью. `step_up` — высота ступеньки, на которую он зашагивает,
  // `stick_down` — на сколько его прижимает к полу вниз; 0 выключает то и другое.
  void update(step_context& context, float seconds, const glm::vec3& gravity, float step_up, float stick_down);
  // Опустить на пол не дальше `distance`. false — пола в пределах нет, позиция прежняя.
  bool stick_to_floor(step_context& context, float distance);
  // Сменить форму, если новая не проникает в мир глубже `max_penetration`. FLT_MAX — без
  // проверки. false — форма прежняя.
  bool set_shape(step_context& context, const JPH::Shape* shape, float max_penetration);

private:
  ref<JPH::CharacterVirtual> controller_;
  world* world_ = nullptr;
  const JPH::BodyFilter* body_filter_ = nullptr;
  std::optional<object_layer> layer_;
  std::string name_;
};

}
