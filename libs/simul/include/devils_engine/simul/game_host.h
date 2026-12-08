#ifndef DEVILS_ENGINE_SIMUL_GAME_HOST_H
#define DEVILS_ENGINE_SIMUL_GAME_HOST_H

#include "devils_engine/utils/log.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cmath> // llround — конверсия double-скорости в рационал на границе
#include <cstdint>
#include <numeric> // gcd — сокращение милли-рационала скорости
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <devils_engine/catalogue/logging.h>
#include <devils_engine/input/core.h>
#include <devils_engine/sound/common.h>
#include <devils_engine/visage/font.h>
#include <devils_engine/visage/font_resource.h>
#include <devils_engine/utils/core.h>
#include <devils_engine/utils/time-utils.hpp>
#include <devils_engine/utils/timeline.h>

#include "frame_capture.h"
#include "game_state.h"
#include "lifecycle.h"
#include "loading_runtime.h"
#include "lua_app_bindings.h"
#include "devils_engine/bindings/resource_bindings.h"
#include "main_runtime.h" // frame_time_from_fps + setup_logging
#include "messages.h"     // generate_task_id + command_sound_devices
#include "pause.h"
#include "standard_broker.h"
#include "startup_resources.h"
#include "systems.h"
#include "window_runtime.h"

// Общий движковый host главного/gameplay потока: владеет lifecycle-скелетом (boot→loading→game),
// runtime-состоянием загрузки, main-frame циклом (окно/ввод/визаж) и runtime-настройками, а всю
// проектную специфику выносит в набор CRTP-хуков `Derived::*`. Форма — продолжение стиля
// shared-state + свободные хелперы `simul` (window_runtime/loading_runtime duck-typed по state):
// generic-методы гоняют состояние проекта через уже существующие хелперы.
//
// Владение состоянием — у ПРОЕКТА (Derived), потому что его тип обычно определён только в .cpp
// (полный тип не виден там, где инстанцируется этот шаблон). Derived держит `state()` и разрушает
// состояние в своём деструкторе; host лишь обращается через `derived().state()`. Проектный state
// наследует `standard_game_state<Broker>` и добавляет мир/сцену рядом.
//
// Проект (Derived) реализует хуки: project_init (аллоцирует standard_game_state-наследника + резолвит
// подсистемы/календарь), asset_registry, begin_project_loading, project_loading_complete,
// on_framebuffer_resize, begin_simulation_frame/update_simulation/end_simulation_frame,
// on_visage_before_update, project_settings_reloaded;
// optional register_project_ui_bindings дополняет gameplay/UI API. Стандартный UI
// startup, engine Lua bindings,
// font GPU-view и sound-state merge принадлежат host; scene-resource composition остаётся проектным.

namespace devils_engine {
namespace simul {

// Присутствие движковых worker-подсистем (= топология потоков из engine boot config).
struct system_presence {
  bool sound = false;
  bool render = false;
  bool assets = false;
};

template <typename Config>
visage::budget_config make_visage_budgets(const Config& c) noexcept {
  return visage::budget_config{
    c.lua_instruction_limit,
    c.lua_wall_time_us,
    c.lua_gc_step_kib,
    c.convert_wall_time_us,
    c.max_vertex_bytes,
    c.max_index_bytes,
    c.max_draw_commands,
    c.disable_after_failures};
}

template <typename Derived, typename Bootstrap, typename Broker>
class game_host : public main_system<Broker> {
public:
  explicit game_host(Bootstrap* boot, const size_t frame_time) noexcept
    : main_system<Broker>(frame_time), bootstrap_(boot) {}

  // ── generic реализации main_system/advancer контракта. НЕ virtual override: их дёргают тонкие
  //    out-of-line форвардеры Derived (simulation::init → host_init и т.д.). Так vtable и
  //    инстанцирование этих трогающих state методов остаются в TU проекта, где его тип полный
  //    (иначе inline-виртуали шаблона инстанцировались бы в TU пользователя при forward-declared state). ──
  void host_init() {
    if (bootstrap_ == nullptr) {
      utils::error{}("game_host: runtime_bootstrap is not set");
    }
    // Проект аллоцирует состояние (тип известен только ему) и резолвит подсистемы/календарь.
    derived().project_init();
    auto& c = derived().state();

    // Единый broker: приходит из runtime (set_broker до init) ИЛИ создаётся локально.
    if (this->broker() != nullptr) {
      c.br = this->broker();
    } else {
      c.owned_br = std::make_unique<Broker>();
      c.br = c.owned_br.get();
    }

    this->set_frame_time(frame_time_from_fps(bootstrap_->engine.main_fps));
    const utils::simulation_rate simulation_rate(
      bootstrap_->engine.simulation_tick_rate);
    simulation_pacer_.reset(simulation_rate);
    c.clocks.set_simulation_rate(simulation_rate);
    c.clocks.set_game_scale(utils::game_time_scale::from_seconds(
      bootstrap_->settings.time.game_seconds,
      bootstrap_->settings.time.real_seconds));

    // Присутствие подсистем = топология engine boot config (worker создан ⇔ флаг включён).
    systems_.sound = bootstrap_->engine.sound_enabled;
    systems_.render = bootstrap_->engine.render_enabled;
    systems_.assets = bootstrap_->engine.assets_enabled;
    apply_sound_settings();

    // Стартовый размер фреймбуфера = из конфига (до создания окна); коллбэк ресайза уточнит.
    c.fb_width = std::max(bootstrap_->settings.window.width, 1u);
    c.fb_height = std::max(bootstrap_->settings.window.height, 1u);
  }

  void host_workers_started() {
    if (!systems_.assets) {
      utils::warn("game_host: assets subsystem is disabled, but gameplay boot requires it");
      request_quit(1);
      return;
    }
    derived().state().lifecycle.start(*this);
  }

  // Живые save/reload настроек с main-потока (UI): settings и key bindings живут в
  // отдельных tavl-файлах; reload прогоняет всю runtime-реакцию
  // (логгирование/частота/скорость/биндинги) через тот же хук, что и
  // app_runtime::reload_settings.
  bool host_save_settings() {
    return simul::save_settings(*bootstrap_);
  }

  bool host_reload_settings() {
    if (!simul::reload_settings(*bootstrap_)) {
      return false;
    }
    this->runtime_settings_reloaded(); // виртуальный: проект форвардит в host_runtime_settings_reloaded
    // Window/device fallback может нормализовать preference уже после TAVL parse.
    return simul::save_settings(*bootstrap_);
  }

  void host_runtime_settings_reloaded() {
    simul::setup_logging(simul::open_project_root(bootstrap_->engine.project_root), bootstrap_->settings.logging);
    auto& c = derived().state();
    apply_window_settings(c, bootstrap_->settings);
    apply_sound_settings();
    if constexpr (requires { bootstrap_->settings.ui; }) {
      if (c.ui) {
        c.ui->set_budgets(make_visage_budgets(bootstrap_->settings.ui));
      }
    }
    // simulation/render/time/calendar — project topology: пользовательский reload их не заменяет.
    derived().project_settings_reloaded();
  }

  // Живая параметрическая настройка скорости геймплея (водораздел live-vs-restart: рестарт не
  // нужен): рациональный множитель ПОВЕРХ номинального world-time mapping из settings.time.
  // Ускорение/замедление = deterministic input — game clock масштабируется, gameplay получает уже
  // отмасштабированный game_dt; ноль запрещён (остановка = pause, не скорость). Runtime settings
  // reload сбрасывает скорость к номиналу (set_game_scale выше).
  // (без дефолта у denominator: одноаргументный вызов однозначно уходит в double-перегрузку ниже)
  bool set_game_speed(const uint32_t numerator, const uint32_t denominator) {
    if (numerator == 0 || denominator == 0) {
      return false;
    }
    const uint64_t game = uint64_t(bootstrap_->settings.time.game_seconds) * numerator;
    const uint64_t engine = uint64_t(bootstrap_->settings.time.real_seconds) * denominator;
    if (game == 0 || engine == 0 || game > UINT32_MAX || engine > UINT32_MAX) {
      return false;
    }
    derived().state().clocks.set_game_scale(utils::game_time_scale(uint32_t(game), uint32_t(engine)));
    return true;
  }

  // Удобная форма для UI: double-множитель конвертируется в рационал ОДИН РАЗ на границе
  // (милли-точность: 1.2 → 1200/1000 → 6/5), дальше вся тайм-математика целочисленная — float
  // не попадает в игровые часы (детерминированное состояние) и не дрейфует округлением по кадрам.
  bool set_game_speed(const double multiplier) {
    if (!(multiplier > 0.0)) {
      return false; // NaN/ноль/отрицательное: остановка времени = pause, не скорость
    }
    const double scaled = multiplier * 1000.0;
    if (scaled >= double(UINT32_MAX)) {
      return false;
    }
    const uint64_t raw = uint64_t(std::llround(scaled));
    if (raw == 0) {
      return false; // < 0.0005 — меньше милли-точности границы
    }
    const uint64_t g = std::gcd(raw, uint64_t(1000));
    return set_game_speed(uint32_t(raw / g), uint32_t(1000 / g));
  }

  // Текущий множитель скорости относительно номинального mapping (1.0 = номинал), для UI.
  double game_speed() const {
    const auto scale = derived().state().clocks.game_scale();
    const auto& t = bootstrap_->settings.time;
    return (double(scale.game_ticks()) * double(t.real_seconds)) /
           (double(scale.engine_ticks()) * double(t.game_seconds));
  }

  bool host_stop_predicate() const {
    if (quit_requested_.load(std::memory_order_acquire)) {
      return true;
    }
    const auto& c = derived().state();
    return c.window != nullptr && input::should_close(c.window);
  }

  void host_update(const size_t time) {
    auto& c = derived().state();
    c.lifecycle.update(*this, time);
    // Wall/presentation time pumps services only. It may decide how many fixed steps are due,
    // but its value is never passed into an authoritative transition.
    const phase_gate gate = compute_phase_gate(c.lifecycle.phase(), c.pause);
    c.clocks.set_game_paused(!gate.run_gameplay);
    c.clocks.advance_frame(time);

    begin_main_frame(c, time, systems_.sound, systems_.render,
                     [this](const uint32_t w, const uint32_t h) { derived().on_framebuffer_resize(w, h); });

    update_engine_services();
    derived().begin_simulation_frame(time, gate);

    simulation_pacer_.add_elapsed(utils::authored_duration{time});
    const uint64_t max_steps = std::max<uint32_t>(
      bootstrap_->engine.max_simulation_steps_per_frame, 1u);
    const uint64_t steps = simulation_pacer_.take_steps(max_steps);
    for (uint64_t i = 0; i < steps; ++i) {
      const utils::simulation_tick tick =
        c.clocks.simulation_now() + utils::simulation_duration{1};
      const utils::game_duration game_dt = c.clocks.advance_simulation(tick);
      derived().update_simulation(tick, game_dt, gate);
    }

    derived().end_simulation_frame(time, gate);

    run_visage_frame(c, time, systems_.render, [this]() {
      advance_sound_state(derived().state());
      derived().on_visage_before_update();
    });
  }

  int exit_code() const noexcept override {
    return app_exit_code_;
  }

  // ── lifecycle_controller host contract (публичны — контроллер их зовёт по шаблону) ──
  void on_lifecycle_enter(const app_state phase) {
    DE_LOG(catalogue::log_domain::main, flow, "lifecycle: enter {}", simul::to_string(phase));
    switch (phase) {
      case app_state::boot: begin_boot(); break;
      case app_state::loading: begin_loading(); break;
      case app_state::game: break;
    }
  }
  void on_lifecycle_tick(const app_state phase, const size_t) {
    switch (phase) {
      case app_state::boot: advance_boot(); break;
      case app_state::loading: advance_loading(); break;
      case app_state::game: break;
    }
  }
  bool lifecycle_phase_complete(const app_state phase) const {
    const auto& c = derived().state();
    switch (phase) {
      case app_state::boot: return c.target_prepared && standard_ui_boot_resources_prepared(c);
      case app_state::loading:
        return c.project_started && c.target_ui_committed && standard_startup_resources_ready(c, systems_.render) &&
               derived().project_loading_complete();
      case app_state::game: return false;
    }
    return false;
  }
  void on_lifecycle_leave(const app_state phase) {
    DE_LOG(catalogue::log_domain::main, flow, "lifecycle: leave {}", simul::to_string(phase));
  }

  // Прогресс загрузки [0,1] для UI: доля достигших target ресурсов + проектный вклад
  // (напр. mock-чанки) через хук project_loading_progress() -> {done, total}.
  double loading_progress() const {
    const auto& c = derived().state();
    const std::pair<size_t, size_t> project = derived().project_loading_progress();
    const size_t total = c.startup_resources.size() + project.second;
    if (total == 0) {
      return 1.0;
    }
    const size_t done = project.first + standard_startup_resources_done(c);
    return double(done) / double(total);
  }

  // Снимок экрана: рендер снимет первый кадр с номером не меньше not_before_frame (0 — ближайший),
  // поток ассетов закодирует его по расширению path (.avif/.png/.ppm). Итог приходит в
  // Derived::on_frame_captured(const command_frame_captured&), если проект его объявил, и в лог.
  // Тот же путь у клавиши `screenshot` (F12 по умолчанию). false — очередь запросов полна.
  bool request_frame_capture(std::string path, const uint64_t not_before_frame = 0) {
    auto& c = derived().state();
    if (c.br == nullptr) {
      return false;
    }
    return c.br->capture_frame.try_push(command_capture_frame{std::move(path), not_before_frame});
  }

  // game→loading по смене runtime-состояния (из UI-биндинга). target резолвится из assets-реестра.
  bool request_runtime_state(const std::string& id) {
    auto* reg = derived().asset_registry();
    if (reg == nullptr) {
      return false;
    }
    return standard_request_runtime_state(derived().state(), reg->handle(id));
  }

protected:
  Derived& derived() noexcept {
    return static_cast<Derived&>(*this);
  }
  const Derived& derived() const noexcept {
    return static_cast<const Derived&>(*this);
  }
  void request_quit(const int code = 0) noexcept {
    app_exit_code_ = code;
    quit_requested_.store(true, std::memory_order_release);
  }
  Bootstrap* bootstrap() noexcept {
    return bootstrap_;
  }
  const Bootstrap* bootstrap() const noexcept {
    return bootstrap_;
  }
  const system_presence& systems() const noexcept {
    return systems_;
  }

private:
  void apply_sound_settings() {
    if constexpr (requires {
                    bootstrap_->settings.sound.master;
                    bootstrap_->settings.sound.device;
                    bootstrap_->settings.sound.music;
                    bootstrap_->settings.sound.talk;
                    bootstrap_->settings.sound.talk_pos;
                    bootstrap_->settings.sound.ui_effect;
                    bootstrap_->settings.sound.sfx;
                  }) {
      auto& c = derived().state();
      const auto gain = [](const float value) { return std::clamp(value, 0.0f, 1.0f); };
      const auto& sound_cfg = bootstrap_->settings.sound;
      c.policy.focused_master_gain = gain(sound_cfg.master);
      if (!systems_.sound || c.br == nullptr) {
        return;
      }

      const bool device_changed = c.sound_device_preference_applied &&
                                  c.sound_device_preference != sound_cfg.device;
      const bool nondefault_startup = !c.sound_device_preference_applied &&
                                      !sound_cfg.device.empty();
      if (device_changed || nondefault_startup) {
        c.br->recreate_sound.try_push(command_recreate_sound_system{sound_cfg.device});
      }
      c.sound_device_preference = sound_cfg.device;
      c.sound_device_preference_applied = true;

      const float live_master = (c.window_active || !c.policy.mute_when_unfocused)
                                  ? c.policy.focused_master_gain
                                  : c.policy.unfocused_master_gain;
      c.br->sound_master_gain.try_push(command_sound_set_master_gain{live_master});
      const auto source = [&c, &gain](const sound::type type, const float value) {
        c.br->sound_source_gain.try_push(command_sound_set_source_gain{
          static_cast<uint32_t>(type), gain(value)});
      };
      source(sound::type::music, sound_cfg.music);
      source(sound::type::talk, sound_cfg.talk);
      source(sound::type::talk_pos, sound_cfg.talk_pos);
      source(sound::type::ui_effect, sound_cfg.ui_effect);
      source(sound::type::sfx, sound_cfg.sfx);
      if constexpr (requires {
                      sound_cfg.directional_coloration.enabled;
                      sound_cfg.directional_coloration.strength;
                      sound_cfg.directional_coloration.behind_high_shelf_db;
                      sound_cfg.directional_coloration.above_high_shelf_db;
                      sound_cfg.directional_coloration.below_high_shelf_db;
                      sound_cfg.directional_coloration.high_shelf_frequency_hz;
                      sound_cfg.directional_coloration.smoothing_ms;
                    }) {
        const auto& source_config = sound_cfg.directional_coloration;
        auto& coloration = c.br->sound_directional_coloration.write_slot();
        coloration.config = sound::directional_coloration_config{
          source_config.enabled,
          source_config.strength,
          source_config.behind_high_shelf_db,
          source_config.above_high_shelf_db,
          source_config.below_high_shelf_db,
          source_config.high_shelf_frequency_hz,
          source_config.smoothing_ms};
        c.br->sound_directional_coloration.publish();
      }
    }
  }

  void start_standard_ui() {
    auto& c = derived().state();
    auto* reg = derived().asset_registry();
    if (reg == nullptr) {
      utils::error{}("game_host: assets registry is required to start UI");
    }

    standard_commit_runtime_state(c);
    c.ui_fonts.clear();
    c.ui_font_h = {};

    for (const auto& ref : c.ui_resources) {
      const auto handle = ref.handle;
      auto* font_resource = handle.template get<visage::font_resource>();
      if (font_resource == nullptr) {
        continue;
      }
      if (font_resource->font() == nullptr) {
        utils::error{}("visage: font resource '{}' produced no font metrics", font_resource->id);
      }
      c.ui_fonts.emplace_back(handle, false);
      DE_LOG(catalogue::log_domain::ui, flow,
             "visage: font '{}' CPU-ready ({} glyphs)",
             font_resource->id,
             font_resource->font()->glyphs.size());
    }

    const std::string_view default_font_id = c.ui_default_font;
    c.ui_font_h = default_font_id.empty()
                    ? (c.ui_fonts.empty() ? demiurg::resource_handle{} : c.ui_fonts.front().first)
                    : reg->handle(default_font_id);
    auto* default_font = c.ui_font_h.template get<visage::font_resource>();
    if (default_font == nullptr || default_font->font() == nullptr ||
        !c.ui_resource_scope->contains(c.ui_font_h)) {
      utils::error{}("visage: default ui font '{}' is missing, has no metrics, or is outside the active UI scope",
                     default_font_id);
    }

    c.ui.reset();
    c.ui_shared = std::make_unique<visage::system>(default_font->font());
    c.ui = std::make_unique<visage::user_interface>(*c.ui_shared);
    if constexpr (requires { bootstrap_->settings.ui; }) {
      c.ui->set_budgets(make_visage_budgets(bootstrap_->settings.ui));
    }
    DE_LOG(catalogue::log_domain::ui, flow,
           "visage: system created (default font '{}', {} fonts total)",
           default_font->id,
           c.ui_fonts.size());

    auto& lua = c.ui->script_state();
    sol::environment env = c.ui->script_env();
    sol::table app = env["app"].get_or_create<sol::table>();
    bindings::install_resource_lua_bindings(lua, env, nullptr, reg, c.ui_resource_scope);
    install_sound_lua_bindings(app, c, bootstrap_->settings, systems_.sound);
    install_window_lua_bindings(
      app,
      c,
      bootstrap_->settings,
      systems_.sound,
      [this]() { request_quit(); });
    install_image_lua_binding(app, c);
    install_app_lifecycle_bindings(app, derived());
    if constexpr (requires { derived().register_project_ui_bindings(); }) {
      derived().register_project_ui_bindings();
    }

    sol::protected_function require = env["require"];
    const auto ret = require(c.ui_entry_script);
    bindings::rethrow_critical_error(lua.lua_state());
    if (!ret.valid()) {
      const sol::error err = ret;
      utils::error{}("visage: could not require entry module '{}': {}", c.ui_entry_script, err.what());
    }
    sol::object entry = ret.return_count() > 0 ? ret.template get<sol::object>() : sol::nil;
    c.ui->set_entry_point(entry);
    DE_LOG(catalogue::log_domain::ui, flow,
           "visage: entry point loaded from demiurg resource '{}'", c.ui_entry_script);
  }

  void update_engine_services() {
    auto& c = derived().state();
    service_frame_captures();
    if (c.sound_devices_requested &&
        !c.sound_devices_logged &&
        c.sound_devices_ready.load(std::memory_order_acquire)) {
      DE_LOG(catalogue::log_domain::sound, flow,
             "main: sound playback devices count {}", c.sound_devices.size());
      for (size_t i = 0; i < c.sound_devices.size(); ++i) {
        DE_LOG(catalogue::log_domain::sound, flow,
               "main: sound device[{}] '{}'", i, c.sound_devices[i]);
      }
      if constexpr (requires { bootstrap_->settings.sound.device; }) {
        auto& preference = bootstrap_->settings.sound.device;
        if (!preference.empty() &&
            std::find(c.sound_devices.begin(), c.sound_devices.end(), preference) == c.sound_devices.end()) {
          utils::warn("sound: configured output device '{}' is unavailable; keeping system default",
                      preference);
          preference.clear();
          c.sound_device_preference.clear();
          save_settings(*bootstrap_);
        }
      }
      c.sound_devices_logged = true;
    }

    for (auto& [handle, committed] : c.ui_fonts) {
      if (committed) {
        continue;
      }
      auto* font_resource = handle.template get<visage::font_resource>();
      if (font_resource == nullptr || !font_resource->usable()) {
        continue;
      }
      if (auto* font = font_resource->font()) {
        font->set_texture_id(font_resource->gpu_index);
      }
      DE_LOG(catalogue::log_domain::ui, flow,
             "main: font atlas '{}' reached GPU (usable), texture slot={}",
             font_resource->id,
             font_resource->gpu_index);
      committed = true;
    }
  }

  void service_frame_captures() {
    auto& c = derived().state();
    if (c.br == nullptr) {
      return;
    }
    static const auto screenshot = input::events::make_event_id("screenshot");
    if (c.window != nullptr && input::events::check_event(screenshot, input::event_state::click_mask)) {
      if (!request_frame_capture(default_screenshot_path())) {
        utils::warn("screenshot: too many captures queued, request dropped");
      }
    }
    command_frame_captured result;
    const auto deliver = [this](const command_frame_captured& r) {
      if constexpr (requires { derived().on_frame_captured(r); }) {
        derived().on_frame_captured(r);
      }
    };
    while (c.br->render_captured.try_pop(result)) {
      deliver(result);
    }
    while (c.br->frame_captured.try_pop(result)) {
      deliver(result);
    }
  }

  // boot: запрос звуковых устройств (engine). Стартовое runtime-состояние готовится по кадрам в
  // advance_boot до pre-external целей. Проектная специфика мира сюда не входит.
  void begin_boot() {
    auto& c = derived().state();
    auto* reg = derived().asset_registry();
    if (reg == nullptr) {
      utils::error{}("game_host: assets registry is required before startup resource binding");
    }

    if (systems_.sound) {
      command_sound_devices devices;
      devices.request_id = generate_task_id();
      devices.out = &c.sound_devices;
      devices.ready = &c.sound_devices_ready;
      c.br->sound_devices.try_push(devices);
      c.sound_devices_requested = true;
      DE_LOG(catalogue::log_domain::sound, flow, "main: requested sound playback devices");
    }

  }

  // Кадр boot: entry -> начальное состояние -> его мета-ресурсы, всё через поток ассетов.
  void advance_boot() {
    auto& c = derived().state();
    auto* reg = derived().asset_registry();
    if (reg == nullptr) {
      utils::error{}("game_host: assets registry is required at boot");
    }
    if (standard_boot_resolve_initial_state(c, *reg, *c.br)) {
      standard_advance_runtime_state(c, *reg, *c.br, true);
    }
  }

  // loading: движковый каркас (generation/gate); allowlist до final, окно и проектная сцена — по
  // кадрам в advance_loading.
  void begin_loading() {
    auto& c = derived().state();
    if (derived().asset_registry() == nullptr) {
      utils::error{}("game_host: assets registry is required at loading");
    }
    standard_enter_loading(c);
  }

  // Кадр loading: подготовка target и запросы final -> окно -> проектная сцена, когда готовы её
  // prepare-ресурсы -> UI. Порядок прежний: проект начинает раньше, чем стартует UI script.
  void advance_loading() {
    auto& c = derived().state();
    auto* reg = derived().asset_registry();
    const bool requested_before = c.loading_requested;
    if (!standard_advance_loading(c, *reg, *c.br, systems_.render)) {
      return;
    }

    // Окно появляется только после минимального boot-набора (UI + первый шрифт готовы).
    if (!requested_before && bootstrap_->settings.window.create_on_start && systems_.render &&
        !bootstrap_->settings.render.headless) {
      create_window_and_notify_render(
        c, bootstrap_->settings, bootstrap_->engine.app_name, this->frame_time());
      apply_runtime_bindings(*bootstrap_);
      // После GLFW canonical-имена уже разрешены: фиксируем реальную эффективную
      // карту. Это также перезапишет синтаксически верный, но семантически невалидный файл.
      save_settings(*bootstrap_);
    }

    if (!c.project_started && standard_project_prerequisites_ready(c)) {
      c.project_started = true;
      derived().begin_project_loading();
    }

    if (c.project_started && !c.target_ui_committed && standard_ui_resources_ready(c, systems_.render)) {
      start_standard_ui();
      c.target_ui_committed = true;
    }
  }

  Bootstrap* bootstrap_ = nullptr;
  utils::fixed_step_accumulator simulation_pacer_{utils::simulation_rate(60)};
  system_presence systems_;
  std::atomic_bool quit_requested_{false};
  int app_exit_code_ = 0;
};

} // namespace simul
} // namespace devils_engine

#endif
