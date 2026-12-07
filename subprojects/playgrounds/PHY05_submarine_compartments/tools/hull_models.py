# Собирает GLB площадки PHY05 из колец-сечений: обшивку, объёмы отсеков и настил.
# Запуск из корня репозитория: python3 subprojects/playgrounds/PHY05_submarine_compartments/tools/hull_models.py
# Обшивка замкнута: люки и иллюминаторы вырезает сетка ячеек, а не модель. Объёмы отсеков
# доходят до обшивки везде, включая днище и сужающиеся концы: корпус целиком доступен изнутри.
import json
import math
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
LAYOUT = os.path.join(HERE, '..', 'resources', 'layout')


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


def room_rings(stations, z0, z1, clip=None):
    zs = [z0] + [z for z, _ in stations if z0 < z < z1] + [z1]
    rings = []
    for z in zs:
        ring = ring_at(stations, z)
        if clip:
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


def clean(positions, indices):
    """Выбросить треугольники нулевой площади: совпавшие вершины колец, где угол рождается."""
    out = []
    for i in range(0, len(indices), 3):
        a, b, c = (positions[j] for j in indices[i:i + 3])
        u = [b[k] - a[k] for k in range(3)]
        v = [c[k] - a[k] for k in range(3)]
        n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]
        if sum(x * x for x in n) > 1e-10:
            out += indices[i:i + 3]
    return positions, out


def merge(*parts):
    """Несколько сеток в одну: части объёма отсека или детали выносной части."""
    positions, indices = [], []
    for part_positions, part_indices in parts:
        indices += [i + len(positions) for i in part_indices]
        positions += list(part_positions)
    return positions, indices


def hexahedron(bottom, top):
    """Выпуклое тело из нижней и верхней четвёрок вершин (обход одинаковый), нормали наружу."""
    positions = list(bottom) + list(top)
    quads = [(0, 1, 2, 3), (4, 5, 6, 7), (0, 1, 5, 4), (1, 2, 6, 5), (2, 3, 7, 6), (3, 0, 4, 7)]
    centre = [sum(p[k] for p in positions) / 8 for k in range(3)]
    indices = []
    for a, b, c, d in quads:
        for tri in ((a, b, c), (a, c, d)):
            p, q, r = (positions[i] for i in tri)
            u = [q[k] - p[k] for k in range(3)]
            v = [r[k] - p[k] for k in range(3)]
            n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]
            out = sum(n[k] * (p[k] - centre[k]) for k in range(3)) > 0
            indices += list(tri) if out else [tri[0], tri[2], tri[1]]
    return clean(positions, indices)


def box(lo, hi):
    (x0, y0, z0), (x1, y1, z1) = lo, hi
    return hexahedron([(x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)],
                      [(x0, y1, z0), (x1, y1, z0), (x1, y1, z1), (x0, y1, z1)])


def coastal():
    def section(xb, xs, xt):
        return [(xb, -.42), (xs, 0), (xs, 1.55), (xt, 2.66), (-xt, 2.66), (-xs, 1.55), (-xs, 0), (-xb, -.42)]
    stations = [(-15.5, section(.612, .672, .516)), (-14.4, section(1.448, 1.59, 1.221)),
                (-13.1, section(2.04, 2.24, 1.72)), (13.1, section(2.04, 2.24, 1.72)),
                (14.5, section(1.489, 1.635, 1.256)), (15.5, section(.734, .806, .619))]
    rooms = [('EngineSpace', -15.5, -8.3, None), ('ElectricalSpace', -8.3, -5.5, None),
             ('BerthsSpace', -5.5, -1.65, None), ('TransitSpace', -1.65, 1.65, (.68, True)),
             ('WetLockSpace', -1.65, 1.65, (.68, False)), ('BridgeSpace', 1.65, 8.9, None),
             ('StoresSpace', 8.9, 15.5, None)]
    meshes = [('HullSkin', *loft(stations))]
    meshes += [(name, *loft(room_rings(stations, z0, z1, clip))) for name, z0, z1, clip in rooms]
    meshes.append(('MainDeck', *fan(deck(stations, 0.0))))
    markers = [('PlantMount', [1.44, 0.0, -11.9]), ('PumpMount', [-1.55, 0.0, -9.3]), ('CabinetMount', [-1.91, 0.0, -7.1]),
               ('CabinetAccess', [-0.76, 0.0, -7.05]), ('BridgeMount', [1.23, 0.0, 5.95]), ('OpticMount', [2.76, 1.47, 1.53]),
               ('FloodControl', [1.74, 0.0, 1.34]), ('BridgeGlass', [2.24, 1.18, 7.38]),
               ('BridgeGlassAccess', [1.23, 0.0, 7.37])]
    write_glb(os.path.join(LAYOUT, 'coastal_boat.glb'), meshes, markers)


def round_hull():
    """Малая лодка круглого сечения: 32-угольник радиуса 1.6 м с центром на высоте 0.75,
    оживальные концы. Дно — пол единственного коридора, над ним ровный настил на высоте 0."""
    sides, centre = 32, .75

    def section(radius):
        return [(radius * math.cos(-math.pi / 2 + 2 * math.pi * k / sides),
                 centre + radius * math.sin(-math.pi / 2 + 2 * math.pi * k / sides)) for k in range(sides)]
    profile = [(-7.0, .6), (-6.5, 1.1), (-5.8, 1.45), (-5.0, 1.6), (5.0, 1.6), (5.8, 1.45), (6.5, 1.1), (7.0, .6)]
    stations = [(z, section(r)) for z, r in profile]
    rooms = [('AftSpace', -7.0, -1.5), ('MidSpace', -1.5, 2.0), ('ForeSpace', 2.0, 7.0)]
    meshes = [('HullSkin', *loft(stations))]
    meshes += [(name, *loft(room_rings(stations, z0, z1))) for name, z0, z1 in rooms]
    meshes.append(('Decking', *fan(deck(stations, 0.0))))
    # Насос стоит под настилом на днище, куда стекает вода: к нему поднимают секцию настила.
    markers = [('PumpMount', [0.45, -0.62, -4.2]), ('PlantMount', [-.75, 0.0, -5.2])]
    write_glb(os.path.join(LAYOUT, 'round_hull.glb'), meshes, markers)


def sail_hull():
    """Трудная модель для требований к GLB: купола на обоих концах (последнее кольцо — торец радиусом
    0.12 м), рубка с покатыми стенками на плоском верху корпуса, средняя секция из двух выпуклых частей
    (корпус и рубка) и выносные части: руль, стабилизаторы, винт. Углы рубки рождаются на кольцах
    основания: в кольце без рубки её вершины совпадают с краями плоского верха."""
    sides, centre, radius = 32, .75, 1.6
    corners = [(radius * math.cos(-math.pi / 2 + 2 * math.pi * k / sides),
                centre + radius * math.sin(-math.pi / 2 + 2 * math.pi * k / sides)) for k in range(sides)]
    # Плоский верх между вершинами 14 и 18: хорда шириной 1.22 м на высоте 2.23 м.
    edge, flat = corners[14][0], corners[14][1]
    plain = corners[:15] + corners[18:]

    def scaled(ring, r):
        s = r / radius
        return [(x * s, centre + (y - centre) * s) for x, y in ring]

    def with_sail(height):
        return corners[:15] + [(edge, height), (-edge, height)] + corners[18:]
    half, roof = 4.6, 3.6
    dome = []
    for i in range(5):
        a = math.pi / 2 * i / 4
        dome.append((half + radius * math.sin(a), max(.12, radius * math.cos(a))))
    profile = sorted([(-z, r) for z, r in dome] + dome)
    body = [(z, scaled(plain, r)) for z, r in profile]
    sail = {-1.4: flat, -0.9: roof, 1.2: roof, 1.8: flat}
    skin = sorted([(z, scaled(with_sail(flat), r)) for z, r in profile] +
                  [(z, with_sail(h)) for z, h in sail.items()])
    rooms = [('AftSpace', profile[0][0], -2.5), ('ForeSpace', 2.5, profile[-1][0])]
    meshes = [('HullSkin', *clean(*loft(skin)))]
    meshes += [(name, *clean(*loft(room_rings(body, z0, z1)))) for name, z0, z1 in rooms]
    # Средняя секция — корпус под плоским верхом и рубка над ним; их общая грань внутренняя.
    sail_part = hexahedron([(edge, flat, -1.4), (-edge, flat, -1.4), (-edge, flat, 1.8), (edge, flat, 1.8)],
                           [(edge, roof, -0.9), (-edge, roof, -0.9), (-edge, roof, 1.2), (edge, roof, 1.2)])
    meshes.append(('MidSpace', *merge(clean(*loft(room_rings(body, -2.5, 2.5))), sail_part)))
    meshes.append(('Decking', *fan(deck(body, 0.0))))
    # Выносные части: корни на обшивке, внутрь отсеков не заходят.
    stern = profile[0][0]
    meshes.append(('Rudder', *box((-.03, flat, -4.5), (.03, 3.0, -3.7))))
    meshes.append(('Fins', *merge(box((radius, .72, -4.5), (2.4, .78, -3.9)), box((-2.4, .72, -4.5), (-radius, .78, -3.9)))))
    meshes.append(('Screw', *merge(box((-.04, centre - .04, stern - .3), (.04, centre + .04, stern)),
                                   box((-.45, centre - .03, stern - .25), (.45, centre + .03, stern - .15)),
                                   box((-.03, centre - .45, stern - .25), (.03, centre + .45, stern - .15)))))
    markers = [('PumpMount', [0.45, -0.62, -4.0]), ('PlantMount', [-.75, 0.0, -3.4])]
    write_glb(os.path.join(LAYOUT, 'sail_hull.glb'), meshes, markers)


def tower_hull():
    """Лодка с верхней рубкой: круглый корпус радиуса 1.8 м с широким плоским верхом (хорда между
    вершинами 13 и 19: 2.0 м на высоте 2.25) и рубка над средней секцией, сильно короче корпуса,
    с потолком, скошенным к носу. Рубка — часть среднего отсека: её объём — вторая выпуклая часть,
    общая грань с корпусом внутренняя. В рубке навесная решётчатая платформа с зазорами у стенок;
    между платформой и кормовой стенкой — колодец лестницы с настила."""
    sides, centre, radius = 32, .75, 1.8
    corners = [(radius * math.cos(-math.pi / 2 + 2 * math.pi * k / sides),
                centre + radius * math.sin(-math.pi / 2 + 2 * math.pi * k / sides)) for k in range(sides)]
    edge, flat = corners[13][0], corners[13][1]
    plain = corners[:14] + corners[19:]

    def scaled(ring, r):
        s = r / radius
        return [(x * s, centre + (y - centre) * s) for x, y in ring]

    def with_tower(height):
        return corners[:14] + [(edge, height), (-edge, height)] + corners[19:]
    profile = [(-7.0, .7), (-6.5, 1.25), (-5.8, 1.62), (-5.0, 1.8), (5.0, 1.8), (5.8, 1.62), (6.5, 1.25), (7.0, .7)]
    body = [(z, scaled(plain, r)) for z, r in profile]
    # Основание рубки z -1.8..2.0; потолок 4.6 у кормы и 4.3 у носа, носовая стенка покатая.
    base_aft, roof_aft, roof_fore, base_fore = (-1.8, flat), (-1.5, 4.6), (1.3, 4.3), (2.0, flat)
    tower = dict([base_aft, roof_aft, roof_fore, base_fore])
    skin = sorted([(z, scaled(with_tower(flat), r)) for z, r in profile] +
                  [(z, with_tower(h)) for z, h in tower.items()])
    rooms = [('AftSpace', profile[0][0], -2.5), ('ForeSpace', 2.5, profile[-1][0])]
    meshes = [('HullSkin', *clean(*loft(skin)))]
    meshes += [(name, *clean(*loft(room_rings(body, z0, z1)))) for name, z0, z1 in rooms]
    tower_part = hexahedron([(edge, flat, base_aft[0]), (-edge, flat, base_aft[0]), (-edge, flat, base_fore[0]),
                             (edge, flat, base_fore[0])],
                            [(edge, roof_aft[1], roof_aft[0]), (-edge, roof_aft[1], roof_aft[0]),
                             (-edge, roof_fore[1], roof_fore[0]), (edge, roof_fore[1], roof_fore[0])])
    meshes.append(('MidSpace', *merge(clean(*loft(room_rings(body, -2.5, 2.5))), tower_part)))
    meshes.append(('Decking', *fan(deck(body, 0.0))))
    # Навесная платформа: прямоугольник 1.7 × 2.25 м, до бортов рубки по 0.15 м, к носу под низким
    # потолком. Колодец лестницы — от платформы до кормовой стенки.
    level, side, aft, fore = 2.4, .85, -.75, 1.5
    meshes.append(('Platform', *fan([(side, level, fore), (side, level, aft), (-side, level, aft), (-side, level, fore)])))
    stern = profile[0][0]
    meshes.append(('Screw', *merge(box((-.04, centre - .04, stern - .3), (.04, centre + .04, stern)),
                                   box((-.45, centre - .03, stern - .25), (.45, centre + .03, stern - .15)),
                                   box((-.03, centre - .45, stern - .25), (.03, centre + .45, stern - .15)))))
    markers = [('PumpMount', [0.45, -0.85, -4.0]), ('PlantMount', [-.9, 0.0, -3.6])]
    write_glb(os.path.join(LAYOUT, 'tower_hull.glb'), meshes, markers)


coastal()
round_hull()
sail_hull()
tower_hull()
print('written coastal_boat.glb, round_hull.glb, sail_hull.glb and tower_hull.glb')
