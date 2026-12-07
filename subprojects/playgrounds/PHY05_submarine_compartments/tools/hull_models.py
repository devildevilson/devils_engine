# Собирает GLB площадки PHY05 из колец-сечений: обшивку, объёмы отсеков, настил, а у tower_hull
# ещё наружный кожух (нужен numpy, около 25 с).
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


def casing_envelope(positions, indices, axis_y, gap=.05, fillet=.4, tube=.02, nose=.8, tail=1.0, tail_open=.08,
                    spacing=.25, node_limit=8192, nodes=3):
    """Наружный кожух вокруг замкнутой обшивки: звёздные сечения от оси (0, axis_y) вдоль Z.
    1. Расстояние до обшивки по лучам сечения на мелкой сетке (угол × Z).
    2. Смещение шаром `gap` (сумма Минковского по образцам): кожух нигде не ближе `gap`.
    3. Замыкание шаром `fillet`: вогнутые углы (основание рубки) получают галтель.
    4. Обтекатели концов: нос скругляется в точку за `nose` м, корма сходится за `tail` м и остаётся
       открытой радиусом `tail_open` под вал.
    5. Сглаживание в трубке: самая гладкая поверхность не ниже шагов 2–4 и не выше их + `tube`;
       грани многоугольника обшивки становятся кругом.
    6. Выход: углы и сечения с неравным шагом там, где форма меняется, сечения не реже `spacing`
       (это и шаг карты повреждений); общий допуск — наименьший, при котором сетка помещается
       в `nodes` узлов по `node_limit` треугольников. Сетка поднимается, чтобы нигде не подойти
       к обшивке ближе `gap`, и режется по сечениям на узлы."""
    import numpy as np
    P = np.array(positions, dtype=float)
    T = np.array(indices).reshape(-1, 3)
    V = P[T]
    z0, z1 = P[:, 2].min(), P[:, 2].max()
    nf, dz = 384, .025
    dt = 2 * np.pi / nf
    zs = np.arange(z0 - tail - .1, z1 + nose + .1, dz) + 1.23e-4
    th = np.arange(nf) * dt
    d = np.stack([np.cos(th), np.sin(th)], 1)

    def cross(a, b):
        return a[..., 0] * b[..., 1] - a[..., 1] * b[..., 0]

    rho = np.zeros((len(zs), nf))
    for j, z in enumerate(zs):
        if z <= z0 or z >= z1:
            continue
        crossing = (V[:, :, 2] > z).sum(1)
        tri = V[(crossing == 1) | (crossing == 2)]
        points = []
        for a, b in ((0, 1), (1, 2), (2, 0)):
            pa, pb = tri[:, a], tri[:, b]
            m = (pa[:, 2] > z) != (pb[:, 2] > z)
            t = np.where(m, (z - pa[:, 2]) / np.where(m, pb[:, 2] - pa[:, 2], 1), 0)
            point = (pa + (pb - pa) * t[:, None])[:, :2] - [0, axis_y]
            point[~m] = np.nan
            points.append(point)
        pts = np.stack(points, 1)
        order = np.argsort(np.isnan(pts[:, :, 0]), 1, kind='stable')
        p = np.take_along_axis(pts, order[:, :2, None], 1)
        e = p[:, 1] - p[:, 0]
        de = cross(d[None, :, :], e[:, None, :])
        safe = np.where(np.abs(de) < 1e-12, 1e-12, de)
        t = cross(p[:, None, 0], e[:, None, :]) / safe
        u = cross(p[:, None, 0], d[None, :, :]) / safe
        hit = (np.abs(de) > 1e-12) & (u >= 0) & (u <= 1) & (t > 0)
        rho[j] = np.where(hit, t, 0).max(0)

    def ball(r, radius, far=True, stride=1):
        # Сумма (far) или разность с шаром по образцам поверхности: луч θ в сечении z встречает шар
        # вокруг образца (φ, z') на дальнем или ближнем корне.
        out = np.zeros_like(r) if far else r.copy()
        reach_z = int(np.ceil(radius / dz))
        least = r[r > 0].min()
        reach_t = int(np.ceil(np.arcsin(min(1.0, radius / max(least, radius))) / dt))
        for oz in range(-reach_z, reach_z + 1, stride):
            g2 = radius * radius - (oz * dz) ** 2
            if g2 <= 0:
                continue
            src = np.zeros_like(r)
            if oz >= 0:
                src[:len(zs) - oz] = r[oz:]
            else:
                src[-oz:] = r[:oz]
            for ot in range(-reach_t, reach_t + 1, stride):
                a = ot * dt
                if abs(a) >= np.pi / 2:
                    continue
                s = np.roll(src, -ot, 1)
                perp2 = (s * np.sin(a)) ** 2
                ok = (s > 0) & (perp2 < g2)
                root = np.sqrt(np.maximum(g2 - perp2, 0))
                if far:
                    out = np.where(ok, np.maximum(out, s * np.cos(a) + root), out)
                else:
                    out = np.where(ok & (r > 0), np.minimum(out, np.maximum(s * np.cos(a) - root, 0)), out)
        return out

    offset = ball(rho, gap)
    # Образцы по всей поверхности обшивки через 2 см: лучи сетки берут стенку, идущую почти вдоль
    # луча, слишком редко, и смещение между ними проседало бы к обшивке.
    samples = []
    for tri in V:
        # Ряды вдоль длинного ребра, через 2 см по высоте треугольника.
        lengths = [np.linalg.norm(tri[(i + 1) % 3] - tri[i]) for i in range(3)]
        i = int(np.argmax(lengths))
        a, b, c = tri[i], tri[(i + 1) % 3], tri[(i + 2) % 3]
        e1, e2 = b - a, c - a
        height = np.linalg.norm(np.cross(e1, e2)) / max(lengths[i], 1e-12)
        n1 = max(1, int(np.ceil(lengths[i] / .02)))
        n2 = max(1, int(np.ceil(height / .02)))
        u, v = np.meshgrid(np.arange(n1 + 1) / n1, np.arange(n2 + 1) / n2, indexing='ij')
        keep = u + v <= 1 + 1e-9
        samples.append(a + u[keep][:, None] * e1 + v[keep][:, None] * e2)
    S = np.concatenate(samples)
    sr = np.hypot(S[:, 0], S[:, 1] - axis_y)
    st = np.arctan2(S[:, 1] - axis_y, S[:, 0])
    reach_z = int(np.ceil(gap / dz)) + 1
    reach_t = int(np.ceil(np.arcsin(min(1.0, gap / max(sr.min(), gap))) / dt)) + 1
    base_j = np.round((S[:, 2] - zs[0]) / dz).astype(int)
    base_k = np.round(st / dt).astype(int)
    for oz in range(-reach_z, reach_z + 1):
        j = base_j + oz
        valid = (j >= 0) & (j < len(zs))
        jj = np.clip(j, 0, len(zs) - 1)
        g2 = gap * gap - (zs[jj] - S[:, 2]) ** 2
        for ot in range(-reach_t, reach_t + 1):
            k = (base_k + ot) % nf
            a = k * dt - st
            perp2 = (sr * np.sin(a)) ** 2
            ok = valid & (g2 > perp2) & (np.cos(a) > 0)
            value = sr * np.cos(a) + np.sqrt(np.maximum(g2 - perp2, 0))
            np.maximum.at(offset, (jj[ok], k[ok]), value[ok])
    closed = np.maximum(ball(ball(offset, fillet, True, 2), fillet, False, 2), offset)
    # Обтекатели: от торца обшивки — кривая с наклоном конца обшивки; нос сходится в точку
    # с касательной поперёк оси, корма — остриём.
    low = closed.copy()

    def row(z):
        return int(round((z - zs[0]) / dz))

    for end, length, sign in ((z1, nose, 1), (z0, tail, -1)):
        start = closed[row(end - sign * .02)]
        slope = (closed[row(end - sign * .02)] - closed[row(end - sign * .22)]) / .2
        m = slope * length
        for j in range(len(zs)):
            t = sign * (zs[j] - end) / length
            if t <= 0 or t >= 1:
                continue
            if sign > 0:
                cap = np.sqrt(1 - t) * (start + (m + start / 2) * t)
            else:
                cap = (1 - t) ** 2 * (start + (2 * start + m) * t)
            low[j] = np.maximum(low[j], np.maximum(cap, 0))
    high = low + tube
    smooth = low.copy()
    for _ in range(800):
        around = (np.roll(smooth, 1, 1) + np.roll(smooth, -1, 1)) / 2
        along = smooth.copy()
        along[1:-1] = (smooth[:-2] + smooth[2:]) / 2
        smooth = np.clip((around + along) / 2, low, high)
        smooth[low <= 0] = 0
    # Выход — сетка «углы × сечения» с неравными шагами: и углы, и сечения жадно выбираются по
    # допуску `tol` между линейной интерполяцией и поверхностью; допуск подбирается под бюджет. Потом сетка поднимается так,
    # чтобы ни один мелкий луч не прошёл ближе смещения: плоский треугольник срезает выпуклый угол.
    # Последнее кольцо носа — не уже 10 см (углы, сгущённые у рубки, на малом кольце слиплись бы),
    # дальше острие одной вершиной; кормовое кольцо открыто радиусом не меньше `tail_open`.
    alive = np.nonzero(smooth.min(1) > .1)[0]
    tip = alive[-1] + 1
    first = next(j for j in range(len(zs)) if smooth[j].min() >= tail_open)
    body = smooth[first:tip]

    def chord(a, b, span, phi):
        return a * b * np.sin(span) / np.maximum(a * np.sin(span - phi) + b * np.sin(phi), 1e-9)

    def pick_angles(tol):
        chosen, k = [0], 0
        while k < nf:
            best = k + 1
            for n in range(k + 2, min(k + nf // 48, nf) + 1):
                a, b = body[:, k], body[:, n % nf]
                f = np.arange(1, n - k)
                if len(f):
                    est = chord(a[:, None], b[:, None], (n - k) * dt, f[None, :] * dt)
                    if np.abs(body[:, (k + f) % nf] - est).max() > tol:
                        break
                best = n
            if best >= nf:
                break
            chosen.append(best)
            k = best
        return chosen

    def pick_stations(ring, tol):
        chosen, j = [0], 0
        last = len(ring) - 1
        while j < last:
            best = j + 1
            for n in range(j + 2, min(j + int(round(spacing / dz)), last) + 1):
                w = (np.arange(j, n + 1) - j) / (n - j)
                lerp = ring[j][None] + (ring[n] - ring[j])[None] * w[:, None]
                if np.abs(ring[j:n + 1] - lerp).max() > tol:
                    break
                best = n
            chosen.append(best)
            j = best
        return chosen

    def layout_for(tol):
        angles = pick_angles(tol)
        stations = pick_stations(body[:, angles], tol)
        return angles, stations, 2 * len(angles) * len(stations) - len(angles)

    def fits(layout):
        angles, stations, _ = layout
        per_node = node_limit // (2 * len(angles))
        return per_node > 0 and -(-(len(stations) - 1 + 1) // per_node) <= nodes

    lo, hi = 1e-4, .2
    for _ in range(20):
        mid = (lo * hi) ** .5
        if fits(layout_for(mid)):
            hi = mid
        else:
            lo = mid
    tol = hi
    angles, stations, _ = layout_for(tol)
    na = len(angles)
    angle = np.array(angles) * dt
    span = np.diff(np.append(angle, 2 * np.pi))
    chosen = [first + j for j in stations]
    zc = zs[chosen]
    out = body[stations][:, angles].copy()
    ca, sa = np.cos(angle), np.sin(angle)
    rows_f = np.nonzero((offset.max(1) > 0) & (zs > zc[0]) & (zs < zc[-1]))[0]
    jf, kf = np.meshgrid(rows_f, np.arange(nf), indexing='ij')
    jf, kf = jf.ravel(), kf.ravel()
    need = np.maximum(offset[jf, kf] + .003, smooth[jf, kf] - tol)
    live = offset[jf, kf] > 0
    jf, kf, need = jf[live], kf[live], need[live]
    iv = np.searchsorted(zc, zs[jf]) - 1
    k0 = np.searchsorted(angle, kf * dt, side='right') - 1
    k1 = (k0 + 1) % na
    dirs = np.stack([np.cos(kf * dt), np.sin(kf * dt), np.zeros(len(kf))], 1)
    origin = np.stack([np.zeros(len(kf)), np.zeros(len(kf)), zs[jf]], 1)
    for _ in range(16):
        def corner(i, k):
            return np.stack([out[i, k] * ca[k], out[i, k] * sa[k], zc[i]], 1)
        A, B, C, D = corner(iv, k0), corner(iv, k1), corner(iv + 1, k0), corner(iv + 1, k1)
        best = np.full(len(need), np.inf)
        for p0, p1, p2 in ((A, B, C), (B, D, C)):
            e1, e2 = p1 - p0, p2 - p0
            h = np.cross(dirs, e2)
            det = (e1 * h).sum(1)
            safe = np.where(np.abs(det) < 1e-12, 1e-12, det)
            sv = origin - p0
            u = (sv * h).sum(1) / safe
            q = np.cross(sv, e1)
            v = (dirs * q).sum(1) / safe
            t = (e2 * q).sum(1) / safe
            inside = (np.abs(det) > 1e-12) & (u >= -1e-6) & (v >= -1e-6) & (u + v <= 1 + 1e-6) & (t > 0)
            best = np.where(inside, np.minimum(best, t), best)
        lack = np.where(np.isfinite(best), need - best, 0)
        if lack.max() <= 0:
            break
        up = np.maximum(lack, 0) * 1.05
        raise_by = np.zeros_like(out)
        for i, k in ((iv, k0), (iv, k1), (iv + 1, k0), (iv + 1, k1)):
            np.maximum.at(raise_by, (i, k), up)
        out += raise_by
    else:
        raise SystemExit(f'casing envelope: after 16 lifts a fine ray still passes {lack.max():.4f} m closer than the gap')
    rings = na
    # Узлы: подряд идущие промежутки между сечениями, у последнего — острие носа.
    per_node = node_limit // (2 * rings)
    parts = []
    first_interval = 0
    intervals = len(chosen) - 1
    while first_interval < intervals:
        last_interval = min(intervals, first_interval + per_node)
        if last_interval == intervals and 2 * rings * (last_interval - first_interval) + rings > node_limit:
            last_interval -= 1
        positions_out, indices_out = [], []
        for i in range(first_interval, last_interval + 1):
            for k in range(rings):
                positions_out.append((float(out[i, k] * ca[k]), float(axis_y + out[i, k] * sa[k]), float(zc[i])))
        for i in range(last_interval - first_interval):
            a, b = i * rings, (i + 1) * rings
            for k in range(rings):
                k1 = (k + 1) % rings
                indices_out += [a + k, a + k1, b + k, a + k1, b + k1, b + k]
        if last_interval == intervals:
            nose_tip = len(positions_out)
            positions_out.append((0.0, float(axis_y), float(zs[tip - 1] + dz)))
            last = (last_interval - first_interval) * rings
            for k in range(rings):
                indices_out += [last + k, last + (k + 1) % rings, nose_tip]
        parts.append((positions_out, indices_out))
        first_interval = last_interval
    inside = rho > 0
    print(f'casing: {sum(len(i) for _, i in parts) // 3} triangles in {len(parts)} nodes, {rings} angles × {len(chosen)} '
          f'stations, tol {tol:.4f} m, '
          f'last lack {lack.max():.4f} m, '
          f'radial gap {(smooth - rho)[inside].min():.3f}..{(smooth - rho)[inside].max():.3f} m')
    return parts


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
    # Винт за кормовым обтекателем кожуха: вал выходит из открытого конца кожуха.
    meshes.append(('Screw', *merge(box((-.04, centre - .04, stern - 1.15), (.04, centre + .04, stern)),
                                   box((-.45, centre - .03, stern - 1.05), (.45, centre + .03, stern - .95)),
                                   box((-.03, centre - .45, stern - 1.05), (.03, centre + .45, stern - .95)))))
    # Наружный кожух — обвод всей лодки: рубка, верх, обтекаемые нос и корма; узлы Casing0, Casing1…
    for k, part in enumerate(casing_envelope(*meshes[0][1:], axis_y=centre)):
        meshes.append((f'Casing{k}', *part))
    markers = [('PumpMount', [0.45, -0.85, -4.0]), ('PlantMount', [-.9, 0.0, -3.6])]
    write_glb(os.path.join(LAYOUT, 'tower_hull.glb'), meshes, markers)


coastal()
round_hull()
sail_hull()
tower_hull()
print('written coastal_boat.glb, round_hull.glb, sail_hull.glb and tower_hull.glb')
