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
#include <utility>
#include <vector>

namespace devils_engine::phy05 {

using JPH::Quat;
using JPH::Vec3;

inline constexpr float tick_seconds = 1.0f / 60;
inline constexpr uint8_t last_damage_stage = 3;
inline constexpr float crew_radius = .28f;
inline constexpr float gravity_acceleration = 9.81f;

enum class region : uint8_t { unassigned = 252, upper_access, outside };
enum class passage : uint8_t {};
enum class patch : uint8_t {};
enum class tile : uint32_t {};
enum class door_kind : uint8_t { door, inner_hatch, outer_hatch };
enum class axis : uint8_t { x, y, z };
enum class device : uint8_t { reactor, relay, local, pump, dock, dive_cycle, optics, light, head, count };
enum class action : uint8_t { use, damage, repair, cut };
enum class target_kind : uint8_t { door, hull, device, tile, panel };

struct target {
  target_kind kind;
  uint32_t index;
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
  // Открытый проём — отверстие: нижний и верхний край по высоте и площадь.
  float sill() const;
  float lintel() const;
  float area() const { return width * clearance; }
};

using shell_face = std::array<Vec3, 4>;
using triangle = std::array<Vec3, 3>;

struct bounds {
  Vec3 min, max;
  bool contains(Vec3 point) const;
};

// Выпуклая часть объёма: грани наружу и их различные плоскости n·p ≤ d.
struct volume_part {
  bounds extents;
  std::vector<triangle> faces;
  std::vector<std::pair<Vec3, float>> planes;

  bool contains(Vec3 point) const;
  // Выпуклый контур сечения на высоте y, Y обнулён.
  std::vector<Vec3> section(float y) const;
};

// Объём отсека — одна или несколько замкнутых выпуклых частей, которые могут касаться
// гранями, но не перекрываются. Общая грань двух частей одного отсека — внутренняя.
struct volume_mesh {
  bounds extents;
  std::vector<triangle> faces;
  std::vector<volume_part> parts;
  std::vector<float> water_volume;
  float capacity;

  bool contains(Vec3 point) const;
  float depth_at(float volume) const;
  float volume_at(float depth) const;
  // Сечения частей на высоте y: по выпуклому контуру на часть, которую высота пересекает.
  std::vector<std::vector<Vec3>> section(float y) const;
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

// Секция настила: ровный лист над неровным дном. Лежит на уровне палубы, поднимается к борту
// поворотом на 90° вокруг петли — линии вдоль Z на внешнем крае, — и срывается целиком струёй
// снизу, чей поток импульса больше `hold`.
enum class panel_state : uint8_t { laid, raised, torn };
inline constexpr float panel_thickness = .03f;

struct deck_panel {
  size_t deck;
  region room;
  std::vector<Vec3> contour;  // верх лежащей секции, выпуклый
  float hinge_x;
  float side;  // +1: от петли секция лежит в сторону +X
  float hold;

  // Вершины призмы секции: лежащей или поднятой к борту.
  std::vector<Vec3> points(bool raised) const;
  Vec3 centre() const;
  bool covers(Vec3 point) const;
};

struct repair_access {
  size_t deck;
  Vec3 feet;
};

enum class aperture_kind : uint8_t { plating, glass };

struct aperture_stage {
  float width, height;
};

struct damage_aperture {
  aperture_kind kind;
  box inset;
  float inward_x;
  std::array<aperture_stage, last_damage_stage + 1> stages;

  std::vector<box> solid(uint8_t stage) const;
};

// Состояние ячейки обшивки — 2 бита. Шов держит как целая ячейка, но виден;
// трещина сочится и ничего не пропускает; дыра пропускает воду, предметы и людей.
enum class plating : uint8_t { intact, welded, cracked, holed };

// Полоса — линейчатый четырёхугольник между двумя прямыми рёбрами (нижним A и верхним B),
// разрезанный на ряды поперёк и ячейки вдоль. Углы ячеек вычисляются, а не хранятся.
// Обход рёбер выбран так, что полоса смотрит из стороны `inner` в `outer`; у треугольной полосы одно
// ребро стянуто в точку, поэтому сторону считает `hull_grid::outward` по диагоналям.
struct plate_strip {
  std::string name;
  std::array<JPH::Float3, 4> corners;  // A_s, A_e, B_s, B_e
  region inner, outer;
  uint32_t first_row = 0, rows = 0;
  uint32_t first_cell = 0, cells = 0;
  uint32_t first_chunk = 0;
  uint16_t chunk_columns = 0;
};

struct plate_row {
  uint32_t first_cell;
  uint16_t cells;
};

struct cell_place {
  uint32_t strip, row, column;
};

// Неявная сетка обшивки: ячейка — (полоса, ряд, столбец). Соседи внутри полосы вычисляются,
// соседи через стык полос хранятся парами в `seams`.
struct hull_grid {
  float step = 0;
  std::vector<plate_strip> strips;
  std::vector<plate_row> rows;
  std::vector<std::pair<tile, tile>> seams;
  uint32_t chunks = 0;

  size_t size() const { return strips.empty() ? 0 : strips.back().first_cell + strips.back().cells; }
  cell_place place(tile which) const;
  std::array<Vec3, 4> corners(tile which) const;
  Vec3 centre(tile which) const;
  Vec3 outward(tile which) const;
  float area(tile which) const;
  const plate_strip& strip(tile which) const;
  uint32_t chunk(tile which) const;
  void neighbours(tile which, std::vector<tile>& out) const;
  // Ячейка того же ряда, в столбец которой проецируется точка.
  tile in_row(tile which, Vec3 point) const;
  // Ячейки куска коллизии: до 8 рядов на 8 столбцов одной полосы.
  void chunk_cells(uint32_t chunk, std::vector<tile>& out) const;
  size_t bytes() const;
};

// Профиль удара: какой узор штампует удар. Ядро — дыра с радиусом, меняющимся по углу
// (`wobble` — доля среднего радиуса, `lobes` — старшая гармоника края); `stretch` вытягивает
// ядро в полосу вдоль хода (скребок о скалу). Вокруг ядра — пояс трещин `rim`, от края ядра
// расходятся `rays` лучей трещин длиной около `ray_length`; `follow` — доля шагов луча, которые
// держатся линии шпангоута или стрингера. Лепестки по краю загнуты внутрь (давление снаружи)
// или наружу (`outward`, внутренний взрыв).
struct impact_profile {
  std::string id, name;
  float core, wobble, stretch, rim, ray_length, follow;
  uint32_t lobes, rays;
  bool outward = false;

  // Наибольшее расстояние от точки удара, куда дотягивается узор.
  float extent() const;
};

// Удар по обшивке в TAVL. С `radius` — круг-проба: ячейки с центром ближе радиуса становятся
// дырой, ещё полтора шага вокруг — трещиной, `crack` оставляет только трещины. С `profile` —
// узор профиля от `seed`; `direction` задаёт ход скребка.
struct plating_hit {
  Vec3 at;
  float radius = 0;
  bool crack = false;
  std::optional<size_t> profile;
  uint32_t seed = 0;
  Vec3 direction = Vec3::sZero();
};

// След удара для отрисовки лепестков: точка, досягаемость узора после кожуха и направление
// загиба. Сам узор выводится из точки, профиля, seed, номеров ячеек и состояния кожуха.
struct impact_record {
  Vec3 at;
  float extent;
  bool outward;
};

struct hull_patch {
  std::string id, name;
  region owner;
  box panel;
  std::optional<repair_access> access;
  uint8_t initial_damage = 0;
  std::optional<damage_aperture> aperture;
};

// Лестница: на ней ходят вверх и вниз без тяжести; ноги поднимаются не выше `stop`.
struct ladder_zone {
  bounds area;
  float stop;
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

// Костюм: предел избыточного давления воды, которое человек в нём выдерживает.
struct suit_kind {
  std::string id, name;
  float limit;  // Па
};

struct pump_outlet {
  region source;
  float rate;
};

// Выносная часть: плавник, руль, винт, обтекатель. Не обшивка: ни ячеек, ни отсека за ней.
struct appendage {
  std::string node;
  std::vector<shell_face> faces;
  uint32_t paint;
  bool collision;
};

// Наружный кожух: лёгкая оболочка снаружи прочного корпуса, один или несколько узлов GLB из
// треугольников; может закрывать только часть корпуса. Зазор под ним — забортная вода, течей кожух не держит. Карта
// повреждений — по треугольникам: целый держит человека и предметы, сорванный пропускает.
// Удар снаружи рвёт кожух в своей досягаемости, а до обшивки доходит ослабленным: радиус круга,
// ядро, пояс и длина лучей узора умножаются на `1 − absorb · доля целого кожуха` в досягаемости. Повторный удар по сорванному
// месту бьёт в полную силу. Ячейка обшивки знает треугольник перед собой (луч по наружной
// нормали, `front`): сварка ячейки изнутри восстанавливает и его.
struct outer_casing {
  std::vector<std::string> nodes;
  std::vector<triangle> faces;
  std::vector<int32_t> front;     // по ячейкам обшивки: треугольник кожуха перед ней или −1
  std::vector<float> clearance;   // по ячейкам: зазор до кожуха по нормали, м (0 — кожуха нет)
  // Сосед через ребро (вершина i, вершина i+1) или −1 у открытого края; нормали вершин —
  // средние по граням вокруг, для плавного затенения.
  std::vector<std::array<int32_t, 3>> next;
  std::vector<std::array<Vec3, 3>> normals;
  uint32_t paint;
  float absorb;
};

// Как вода обращается с человеком — игровые ручки, а не физика. Суффикс имени в TAVL — единица:
// `_s` секунды, `_f` доля силы потока, `_p` проценты, `_mps` м/с, `_m` метры.
// Первичный напор (`surge_s` после появления источника: открытия проёма, новой или выросшей
// пробоины) бьёт в полную силу и сбивает с ног. Потом поток уже не сбивает, а сносит долей по
// состоянию человека: в сухом отсеке `dry_f`, по мере погружения плавно до `neck_f` у воды по шею,
// вплавь `swimming_f`; в отсеке, заполненном на `open_sea_p` объёма и больше, не сносит вовсе.
// Несбитый человек цепляется руками и продвигается по своему ходу хотя бы на `grip_mps`.
// Человек идёт по дну, пока вода над полом под ним не выше `neck_m`, и тем медленнее, чем глубже:
// по шею — `neck_mps`. Глубже он плывёт; встаёт, когда вода снова ниже шеи.
// Затопленная струя гаснет в воде отсека: на каждые `jet_fade_m` пути под водой её поток
// импульса и скорость падают в e раз; вышедшая из воды вверх поднимается на остаток v²/2g.
struct water_handling {
  float surge_s = 3;
  float dry_f = .35f;
  float neck_f = .05f;
  float swimming_f = .1f;
  float open_sea_p = 90;
  float grip_mps = .5f;
  float neck_m = 1.45f;
  float neck_mps = .5f;
  float jet_fade_m = 1;
};

struct boat_layout {
  std::string name;
  float radius, parallel_half_length, section_z, lower_floor, section_wall, section_headroom, outer_water;
  // Метры воды над поверхностью бассейна. В игре напор считается разностью ключей чанков
  // и локальных смещений; здесь глубина задаёт виртуальную поверхность над лодкой.
  float depth = 0;
  float discharge = .6f;
  Vec3 fairing_scale, spawn, cargo_spawn;
  std::optional<Vec3> item_spawn;
  std::optional<bounds> pool;
  std::vector<ladder_zone> ladders;
  std::vector<shell_face> shell;
  std::optional<bounds> imported_shell;
  std::vector<appendage> appendages;
  std::optional<outer_casing> casing;
  std::vector<box> fixtures;
  std::vector<compartment> compartments;
  std::vector<doorway> passages;
  std::vector<hull_patch> patches;
  hull_grid plating;
  std::vector<impact_profile> profiles;
  std::vector<plating_hit> hits;
  std::vector<deck_plan> decks;
  std::vector<deck_panel> panels;
  std::vector<medium_zone> media;
  std::vector<bounds> reserved;
  std::array<std::optional<equipment>, size_t(device::count)> devices;
  std::vector<indicator> indicators;
  std::vector<device> pump_power, optic_power;
  std::optional<lock_cycle> wet_lock, dock_lock;
  std::optional<pump_outlet> pump;
  // Без костюма человек выдерживает столько избыточного давления, Па.
  float bare_limit = 2e5f;
  std::vector<suit_kind> suits;
  // Поток импульса струи, пришедшийся на тело, сильнее этого сбивает с ног, Н.
  float knockdown = 300;
  water_handling handling;

  float surface() const { return outer_water + depth; }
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
  // Упасть самому: человек становится куклой, как сбитый с ног.
  bool fall = false;
  // Прыгнуть с опоры.
  bool jump = false;
};

// Струя через отверстие: устье, направление течения, скорость и расход. Трещина даёт брызги:
// они видны и слышны, но не толкают. Поток импульса ρ·Q·v сохраняется вдоль струи, а струя
// расширяется конусом, поэтому на тело приходится доля потока, которую тело перекрывает.
// `length` — свободный путь до первой преграды; в воздухе (`ballistic`) струя падает.
struct jet {
  Vec3 mouth, axis;
  float speed, radius, flow;
  bool spray = false;
  float length = 0;
  bool ballistic = false;
  float floor = -1e9f;  // пол, по которому растекается падающая струя
  float age = 0;        // секунды с появления источника или его последнего роста
  // Путь затопленной струи под водой отсека и длина, на которой вода гасит её в e раз.
  float wet = 0;
  float fade = 0;

  // Поток импульса на расстоянии `along` от устья: под водой он гаснет на пути `wet`.
  float momentum(float along = 0) const;
  // Радиус конуса и середина струи на расстоянии `along` от устья.
  float width(float along) const;
  Vec3 centre(float along) const;
};

// Течь — связная группа дыр (или трещин) с одной парой сторон: одна струя и один расход.
// Площадь трещины — ширина щели на длину ячейки.
struct hull_leak {
  std::vector<tile> cells;
  region inner, outer;
  bool crack;
  float area, low, high;
  Vec3 centre, normal;
  float flow = 0;  // положительный — в сторону `inner`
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
  // Ячейка обшивки: удар делает целую трещиной, трещину дырой; сварка закрывает трещину
  // и дыру, у которой есть недырявый сосед, и кладёт наружный кожух перед ячейкой; резак
  // сразу делает дыру, а кусок обшивки, который разрез отделил от остального корпуса,
  // выпадает. Устройство удар ломает, сварка чинит, резак не трогает. Секция настила: `use`
  // поднимает и опускает её, сорванную кладёт на место. Сбитый с ног и выведенный из строя
  // ничего не делает.
  bool operated(target item, action operation);
  // Удары — событие мира, а не действие человека. Удар снаружи сначала рвёт наружный кожух
  // и доходит до обшивки ослабленным (`outer_casing`).
  // Удар по обшивке в точке: дыра в радиусе, трещины на полтора шага вокруг.
  void strike(Vec3 at, float radius);
  // Удар профилем: узор от seed; `direction` — ход скребка вдоль обшивки.
  void strike(Vec3 at, size_t profile, uint32_t seed, Vec3 direction = Vec3::sZero());
  std::span<const impact_record> impacts() const;
  // Что под прицелом. Для инструмента (`tool`) настил прозрачен: видна обшивка под ним, а
  // устройства под настилом остаются закрыты, пока секцию не поднимут.
  std::optional<target> aim(Vec3 eye, Vec3 direction, bool tool = false) const;
  void set_optic_heading(float heading);
  // Переставить мелкий предмет (или ящик) с заданной скоростью.
  void toss(Vec3 from, Vec3 velocity, bool cargo = false);

  std::span<const box> fixtures() const;
  Vec3 feet() const;
  Vec3 eye() const;
  box cargo() const;
  std::optional<box> item() const;
  box hull_marker(patch which) const;
  box device_marker(device which) const;
  bool crouched() const;
  // Пловец лежит: капсула вдоль направления плавания, голова впереди.
  bool swimming() const;
  Quat body_rotation() const;
  panel_state panel(size_t which) const;
  struct collision_stats {
    size_t bodies = 0, triangles = 0, bytes = 0;
  };
  collision_stats plating_collision() const;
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
  plating state(tile which) const;
  // Цел ли треугольник кожуха `boat_layout::casing`.
  bool casing_intact(size_t face) const;
  size_t casing_torn() const;
  // Первое твёрдое на отрезке — расстояние до него; для проверок проходимости.
  std::optional<float> ray(Vec3 from, Vec3 to) const;
  // Расход пробоины, в которую входит ячейка: положительный — внутрь отсека `inner`.
  float inflow(tile which) const;
  size_t open_cells() const;
  // Избыточное давление воды в точке отсека (или моря), Па: ρ·g·(напор − высота) под водой.
  // Напор отсека со свободной поверхностью — её высота; у залитого целиком — давление, которое
  // задают открытые в него отверстия и проёмы, не ниже потолка.
  float pressure(region where, float y) const;
  float head(region where) const;
  // Манометр двери: давление стороны `a` минус стороны `b` на пороге, Па.
  float door_difference(passage which) const;
  // Расход через открытый проём, м³/с: положительный — в сторону `a`.
  float door_flow(passage which) const;
  // Костюм: номер в `boat_layout::suits` или без костюма. Давление сверх предела дольше
  // полсекунды выводит человека из строя: он не двигается и ничего не делает до сброса.
  void wear(std::optional<size_t> suit);
  std::optional<size_t> suit() const;
  float ambient() const;
  float pressure_limit() const;
  bool incapacitated() const;
  // Сбит с ног: струя толкает сильнее `boat_layout::knockdown`, и человек становится куклой.
  // Кукла ничего не делает; встаёт, когда успокоилась и рядом есть пол, над которым вода не выше
  // шеи и помещается стоящий или присевший; в глубокой воде — всплывает пловцом. Встающий тоже
  // ничего не делает, а шаг набирает постепенно.
  bool knocked_down() const;
  // Лежит куклой (не встаёт).
  bool ragdoll() const;
  // Звенья куклы, пока человек лежит или встаёт; иначе пусто.
  std::vector<box> doll() const;
  // Сила струй на теле сейчас, Н.
  float jet_force() const;
  std::span<const hull_leak> leaks() const;
  std::span<const jet> jets() const;
  uint64_t tick() const;

private:
  struct world;
  std::unique_ptr<world> data;
};

}
