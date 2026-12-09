# Собирает coastal_boat.glb комплекта катера submarine_coop из колец-сечений: обшивку, объёмы отсеков, настил и опорные
# точки постов и оборудования. Копия coastal() из tools/hull_models.py PHY05 (площадка заморожена) с узлами постов игры
# (*Mount) и стыковочным шлюзом у правого борта (DockLockSpace, срез P5).
# Запуск из корня репозитория: python3 subprojects/submarine_coop/tools/coastal_boat.py
# Обшивка замкнута: люки и иллюминаторы вырезает сетка ячеек, а не модель.
import json
import math
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
TARGET = os.path.join(HERE, '..', 'resources', 'boats', 'coastal', 'coastal_boat.glb')


def write_glb(path, meshes, markers):
    """meshes: [(name, positions, indices)], markers: [(name, [x, y, z])]."""
    blob = bytearray()
    j = {'asset': {'version': '2.0'}, 'scene': 0, 'scenes': [{'nodes': []}], 'nodes': [], 'meshes': [],
         'accessors': [], 'bufferViews': [], 'buffers': []}
    for name, positions, indices in meshes:
        offset = len(blob)
        for p in positions:
            blob += struct.pack('<3f', *p)
        j['bufferViews'].append({'buffer': 0, 'byteOffset': offset, 'byteLength': 12 * len(positions), 'target': 34962})
        lo = [min(p[i] for p in positions) for i in range(3)]
        hi = [max(p[i] for p in positions) for i in range(3)]
        j['accessors'].append({'bufferView': len(j['bufferViews']) - 1, 'componentType': 5126, 'count': len(positions),
                               'type': 'VEC3', 'min': lo, 'max': hi})
        offset = len(blob)
        assert len(positions) < 65536
        for i in indices:
            blob += struct.pack('<H', i)
        blob += b'\0' * (-len(blob) % 4)
        j['bufferViews'].append({'buffer': 0, 'byteOffset': offset, 'byteLength': 2 * len(indices), 'target': 34963})
        j['accessors'].append({'bufferView': len(j['bufferViews']) - 1, 'componentType': 5123, 'count': len(indices),
                               'type': 'SCALAR'})
        j['meshes'].append({'primitives': [{'attributes': {'POSITION': len(j['accessors']) - 2},
                                            'indices': len(j['accessors']) - 1}]})
        j['nodes'].append({'name': name, 'mesh': len(j['meshes']) - 1})
    for name, at in markers:
        j['nodes'].append({'name': name, 'translation': at})
    j['scenes'][0]['nodes'] = list(range(len(j['nodes'])))
    j['buffers'].append({'byteLength': len(blob)})
    js = json.dumps(j, separators=(',', ':')).encode()
    js += b' ' * (-len(js) % 4)
    out = struct.pack('<III', 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(blob))
    out += struct.pack('<II', len(js), 0x4E4F534A) + js + struct.pack('<II', len(blob), 0x004E4942) + bytes(blob)
    open(path, 'wb').write(out)

def loft(rings):
    """rings: [(z, [(x, y), ...])] с одинаковым числом вершин, обход против часовой стрелки в XY.
    Возвращает замкнутую сетку с нормалями наружу: боковые полосы и торцы веером."""
    positions, indices = [], []
    n = len(rings[0][1])
    for z, ring in rings:
        assert len(ring) == n
        positions += [(x, y, z) for x, y in ring]
    def outside(tri, p):
        a, b, c = (positions[i] for i in tri)
        u = [b[k] - a[k] for k in range(3)]
        v = [c[k] - a[k] for k in range(3)]
        n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]
        return sum(n[k] * (positions[p][k] - a[k]) for k in range(3)) > 1e-9
    for k in range(len(rings) - 1):
        a, b = k * n, (k + 1) * n
        for i in range(n):
            i1 = (i + 1) % n
            # Скрученный четырёхугольник делится по диагонали, сохраняющей выпуклость.
            if outside((a + i, a + i1, b + i1), b + i):
                indices += [a + i, a + i1, b + i, a + i1, b + i1, b + i]
            else:
                indices += [a + i, a + i1, b + i1, a + i, b + i1, b + i]
    last = (len(rings) - 1) * n
    for i in range(1, n - 1):
        indices += [0, i + 1, i]
        indices += [last, last + i, last + i + 1]
    return positions, indices

def fan(points):
    positions = list(points)
    indices = []
    for i in range(1, len(points) - 1):
        indices += [0, i, i + 1]
    return positions, indices

def clip_x(ring, x, keep_left):
    """Сечение по плоскости X = x, сохраняя часть слева (или справа); обход сохраняется."""
    inside = (lambda p: p[0] <= x) if keep_left else (lambda p: p[0] >= x)
    result = []
    for i, p in enumerate(ring):
        q = ring[(i + 1) % len(ring)]
        if inside(p):
            result.append(p)
        if inside(p) != inside(q):
            t = (x - p[0]) / (q[0] - p[0])
            result.append((x, p[1] + (q[1] - p[1]) * t))
    return result

def lerp_ring(a, b, t):
    return [(pa[0] + (pb[0] - pa[0]) * t, pa[1] + (pb[1] - pa[1]) * t) for pa, pb in zip(a, b)]

def ring_at(stations, z):
    for (z0, r0), (z1, r1) in zip(stations, stations[1:]):
        if z0 <= z <= z1:
            return lerp_ring(r0, r1, (z - z0) / (z1 - z0))
    raise ValueError(z)

def room_rings(stations, z0, z1, clips=()):
    """Кольца отсека от z0 до z1, обрезанные плоскостями X = x (clips: [(x, keep_left)])."""
    zs = [z0] + [z for z, _ in stations if z0 < z < z1] + [z1]
    rings = []
    for z in zs:
        ring = ring_at(stations, z)
        for clip in clips:
            ring = clip_x(ring, *clip)
        rings.append((z, ring))
    return rings

def deck(stations, y):
    """Настил на высоте y: хорда сечения у каждой станции, где обшивка ниже настила."""
    left, right = [], []
    for z, ring in stations:
        xs = []
        for i, p in enumerate(ring):
            q = ring[(i + 1) % len(ring)]
            if (p[1] - y) * (q[1] - y) < 0 or p[1] == y:
                t = 0 if p[1] == y else (y - p[1]) / (q[1] - p[1])
                xs.append(p[0] + (q[0] - p[0]) * t)
        if len(set(round(x, 5) for x in xs)) >= 2:
            left.append((min(xs), y, z))
            right.append((max(xs), y, z))
    return right[::-1] + left

def coastal(dock_lock=True):
    def section(xb, xs, xt):
        return [(xb, -.42), (xs, 0), (xs, 1.55), (xt, 2.66), (-xt, 2.66), (-xs, 1.55), (-xs, 0), (-xb, -.42)]
    stations = [(-15.5, section(.612, .672, .516)), (-14.4, section(1.448, 1.59, 1.221)),
                (-13.1, section(2.04, 2.24, 1.72)), (13.1, section(2.04, 2.24, 1.72)),
                (14.5, section(1.489, 1.635, 1.256)), (15.5, section(.734, .806, .619))]
    # Центральный проход делится по X: левее 0,68 — водолазный шлюз (левый борт, +X), правее -1,2 — стыковочный шлюз
    # (правый борт): между ними остаётся проход шириной 1,88 м, его двери в переборках — на X от -1,04 до 0,32.
    transit = [(.68, True)] + ([(DOCK_WALL, False)] if dock_lock else [])
    rooms = [('EngineSpace', -15.5, -8.3, []), ('ElectricalSpace', -8.3, -5.5, []),
             ('BerthsSpace', -5.5, -1.65, []), ('TransitSpace', -1.65, 1.65, transit),
             ('WetLockSpace', -1.65, 1.65, [(.68, False)])]
    if dock_lock:
        rooms.append(('DockLockSpace', -1.65, 1.65, [(DOCK_WALL, True)]))
    rooms += [('BridgeSpace', 1.65, 8.9, []), ('StoresSpace', 8.9, 15.5, [])]
    meshes = [('HullSkin', *loft(stations))]
    meshes += [(name, *loft(room_rings(stations, z0, z1, clips))) for name, z0, z1, clips in rooms]
    meshes.append(('MainDeck', *fan(deck(stations, 0.0))))
    markers = [('PlantMount', [1.44, 0.0, -11.9]), ('PumpMount', [-1.55, 0.0, -9.3]), ('CabinetMount', [-1.91, 0.0, -7.1]),
               ('CabinetAccess', [-0.76, 0.0, -7.05]), ('BridgeMount', [1.23, 0.0, 5.95]), ('OpticMount', [2.76, 1.47, 1.53]),
               ('FloodControl', [1.74, 0.0, 1.34]), ('BridgeGlass', [2.24, 1.18, 7.38]),
               ('BridgeGlassAccess', [1.23, 0.0, 7.37])]
    # Узлы постов игры: лицо поста объявлено в TAVL относительно узла.
    markers += [('HelmMount', [1.28, 0, 8.595]), ('StatusMount', [-1.64, 0, 8.895]), ('RailMount', [-2.235, 0, 7.61]),
                ('RadioMount', [-2.235, 0, 4.86]), ('LockerMount', [1.395, 0, -3.61]), ('BreakerMount', [1.29, 0, -8.295]),
                ('EngineeringMount', [1.505, 0, -5.505]), ('AirlockMount', [0.675, 0, 0])]
    if dock_lock:
        # Табличка стыковочного шлюза — над его внутренним люком, со стороны прохода.
        markers.append(('DockMount', [DOCK_WALL + .005, 0, 0]))
    return meshes, markers


# Стенка стыковочного шлюза: камера от правого борта (X = -2,24) до X = -1,2, глубина 1,04 м, длина 3,3 м.
DOCK_WALL = -1.2

if __name__ == '__main__':
    import sys
    path = sys.argv[1] if len(sys.argv) > 1 else TARGET
    write_glb(path, *coastal(dock_lock='--without-dock' not in sys.argv))
    print('written', os.path.normpath(path))
