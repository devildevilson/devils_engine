#pragma once

#include <filesystem>

#include "lab.h"

namespace devils_engine::phy05 {

class glb_model {
public:
  explicit glb_model(const std::filesystem::path& path);
  ~glb_model();

  std::vector<triangle> mesh(std::string_view node) const;
  Vec3 origin(std::string_view node) const;

private:
  struct document;
  std::unique_ptr<document> data;
};

bounds extent_of(std::span<const triangle> faces);
// Объём отсека из узла GLB: связные части сетки, каждая замкнута, согласованно ориентирована
// и выпукла; части не перекрываются. Отказ называет файл, узел, часть и место нарушения.
volume_mesh closed_volume(std::vector<triangle> faces, std::string_view source, std::string_view node);
std::vector<Vec3> footprint(std::span<const triangle> faces, std::string_view node);
std::vector<Vec3> intersect_footprints(std::vector<Vec3> subject, std::span<const Vec3> clip);

// Плоская грань выпуклого объёма: выпуклый контур против часовой стрелки, если смотреть снаружи.
struct planar_face {
  std::vector<Vec3> outline;
  Vec3 normal;
  // Площадь самих треугольников грани: меньше площади контура — грань не выпукла или их несколько.
  float covered = 0;
};

// `snapped` округляет углы до миллиметра; сетке обшивки нужны точные углы.
std::vector<planar_face> planar_faces(std::span<const triangle> faces, bool snapped = true);
bool on_surface(Vec3 point, Vec3 normal, std::span<const triangle> skin);

// Арматура, вырезающая себе место в сетке обшивки: люк, дверь, иллюминатор. `hull` — на
// наружной обшивке; иначе на переборке между отсеками.
struct plating_cutout {
  std::string name;
  box area;
  bool hull;
};

// Сетка обшивки из замкнутой сетки корпуса и объёмов отсеков. Корпус — лофт вдоль Z:
// кольца-сечения в каждом Z вершин корпуса, объёмов и арматуры; торцы и переборки — плоские
// участки. Каждый отрезок сечения между изломами и границами отсеков или арматуры становится
// полосой ячеек с шагом `step`. Зазор, отсек без обшивки или обшивка без отсека — критическая ошибка.
hull_grid build_plating(std::span<const triangle> skin, std::span<const compartment> rooms,
                        std::span<const plating_cutout> cutouts, float step, std::string_view source);

}
