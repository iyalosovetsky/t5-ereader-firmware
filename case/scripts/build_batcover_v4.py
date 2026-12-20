# Кришка акумулятора V4 під надруковану основу V9 (основу не змінюємо).
# V4: V3 трохи бовталась — гачок тепер із натягом 0.15 мм на скосі основи (тягне кришку до основи й центрує).
# V3 (висота купола 5.8 — на 0.6 більша за стару): V2 лягала, але не трималась (зачіп 0.35 на скосі 45° замалий для PETG) — зачіп 0.7, гачок 0.9, вершина на y=8.0.
# Стара кришка (batCover з V3/V4) не защіпалась: зуби на 0.7 мм товщі за проріз, гачок на 0.6 мм не діставав
# до скосу зсередини основи, обідок заходив в основу на 0.4–0.6 мм.
import os; CASE = os.environ.get("T5CASE", os.path.join(os.getcwd(), "case"))
import FreeCAD as App, Part, Mesh, math, json
V = App.Vector
d9 = App.openDocument(os.path.join(CASE, "lilygo4.7V9.FCStd"))
main = d9.getObject("main_V9").Shape.copy()
Y0, H, T = 10.0, 5.8, 0.9               # обідок на поверхні основи, висота купола, стінка
X0, X1, Z0, Z1, RC = -60.65, -0.05, -17.4, 25.2, 4.6   # контур кришки (на 0.6 більший за старий — місце для гачків)
RT = 3.0                                # заокруглення по периметру
CH = RT * (2 - math.sqrt(2))            # біля стола (друк куполом донизу) дуга переходить у скіс 45°
def rbox(x0, x1, y0, y1, z0, z1, r):
    b = Part.makeBox(x1 - x0, y1 - y0, z1 - z0, V(x0, y0, z0))
    return b.makeFillet(r, [e for e in b.Edges if abs(e.Vertexes[0].Point.y - e.Vertexes[1].Point.y) > 1e-6])
def top_edges(s, y):
    return [e for e in s.Edges if abs(e.BoundBox.YMin - y) < 1e-6 and abs(e.BoundBox.YMax - y) < 1e-6]
ob = rbox(X0, X1, Y0, Y0 + H, Z0, Z1, RC)
outer = ob.makeFillet(RT, top_edges(ob, Y0 + H)).common(ob.makeChamfer(CH, top_edges(ob, Y0 + H)))
ib = rbox(X0 + T, X1 - T, Y0 - 1, Y0 + H - T, Z0 + T, Z1 - T, RC - T)
inner = ib.makeFillet(RT - T, top_edges(ib, Y0 + H - T))
cover = outer.cut(inner)
# гачки: (вісь «назовні», край прорізу E, проріз уздовж іншої осі a0..a1)
NOTCH = [("top", (0, 0, 1), 23.9, (-50.85, -40.85)), ("bottom", (0, 0, -1), -16.1, (-35.35, -25.35)),
         ("left", (-1, 0, 0), -59.35, (-1.1, 8.9)), ("right", (1, 0, 0), -1.35, (-1.1, 8.9))]
CL, TA, SW = 0.15, 0.9, 0.25            # зазор до краю прорізу, товщина гачка, зазор з боків
P, YP = 0.7, 8.25                      # виступ гачка за край прорізу і де його вершина (скіс основи — y 7.6..8.8)
YT = 6.4                                # кінець гачка
def hook(out, E, a):
    s = 1 if sum(out) > 0 else -1
    # профіль у координатах (y, u), u — відстань «назовні» від краю прорізу E
    u0 = -CL; ui = -CL - TA
    prof = [(Y0 + H - T + 0.01, ui), (Y0 + H - T + 0.01, u0), (YP + (P - u0), u0),
            (YP, P), (YP - (P - u0) / math.tan(math.radians(30)), u0), (YT, u0), (YT, ui + 0.3), (YT + 0.3, ui)]
    a0, a1 = a[0] + SW, a[1] - SW
    if out[2] != 0:   # верх/низ: u уздовж z, ширина вздовж x
        pts = [V(a0, y, E + s * u) for y, u in prof]
        f = Part.Face(Part.makePolygon(pts + [pts[0]])); return f.extrude(V(a1 - a0, 0, 0))
    pts = [V(E + s * u, y, a0) for y, u in prof]
    f = Part.Face(Part.makePolygon(pts + [pts[0]])); return f.extrude(V(0, 0, a1 - a0))
hooks = [hook(o, E, a) for _, o, E, a in NOTCH]
for h in hooks: cover = cover.fuse(h)
cover = cover.removeSplitter()
out = [f"кришка valid={cover.isValid()} solids={len(cover.Solids)} V={cover.Volume:.1f}; ∩основа (натяг гачків) {cover.common(main).Volume:.4f}; ∩основа без гачків {outer.cut(inner).common(main).Volume:.4f}"]
for k in (0.05, 0.10, 0.15, 0.20):
    hh = [h.copy() for h in hooks]
    for (nm, o, E, a), h in zip(NOTCH, hh): h.translate(V(-o[0] * k, 0, -o[2] * k))
    out.append(f"гачки відігнуті всередину на {k}: ∩основа {sum(h.common(main).Volume for h in hh):.4f}")
# обідок має лежати на основі: під кільцем обідка на y=9.95 — суцільна основа
ring = rbox(X0, X1, 9.9, 9.95, Z0, Z1, RC).cut(rbox(X0 + T, X1 - T, 9.8, 10.05, Z0 + T, Z1 - T, RC - T))
out.append(f"під обідком основа: {ring.common(main).Volume / ring.Volume * 100:.1f}% площі")
# гачки й стінка: зазор
band = Part.makeBox(200, 1.5, 200, V(-100, 10.5, -100))     # y 10.5..12 — там, де гачок гнеться
wall = outer.cut(inner).common(band)
for (nm, o, E, a), h in zip(NOTCH, hooks):
    ym = (Y0 + H - T) - (RT - T) + math.sqrt((RT - T) ** 2 - ((RT - T) - 0.55) ** 2)   # де гачок зливається з заокругленням стелі
    L = ym - YP
    out.append(f"гачок {nm}: зазор до стінки кришки (y 10.5..12) {h.common(band).distToShape(wall)[0]:.2f}, вільна довжина ≈ {L:.1f} мм, прогин {P:.2f}, деформація ≈ {1.5 * TA * P / L**2 * 100:.1f}%")
# вставляння: зсув кришки назовні; перетин лише на гачках, найбільший прогин = P + CL... міряємо глибину
for dy in (0.0, 0.1, 0.2, 0.5, 1.0, 1.5, 2.0, 3.0):
    c = cover.copy(); c.translate(V(0, dy, 0)); v = c.common(main).Volume
    out.append(f"кришка підняти на {dy}: ∩основа {v:.3f}")
cover_print = cover.copy()
doc = App.newDocument("batcoverV4")
o = doc.addObject("Part::Feature", "batCover_V4"); o.Shape = cover
o = doc.addObject("Part::Feature", "main_V9"); o.Shape = main
doc.saveAs(os.path.join(CASE, "lilygo4.7-batcover-V4.FCStd"))
s = cover.copy(); s.rotate(V(0, 0, 0), V(1, 0, 0), 90)     # купол на стіл: +y → +z, потім перевернути
s.rotate(V(0, 0, 0), V(1, 0, 0), 180)
b = s.BoundBox; s.translate(V(-(b.XMin + b.XMax) / 2, -(b.YMin + b.YMax) / 2, -b.ZMin))
m = Mesh.Mesh(); m.addFacets(s.tessellate(0.01)); m.write(os.path.join(CASE, "lilygo4.7-batcover-V4.stl"))
bb = s.BoundBox
worst = 0
for f in s.Faces:
    u0, u1, v0, v1 = f.ParameterRange; nn = f.normalAt((u0 + u1) / 2, (v0 + v1) / 2)
    if nn.z < -0.01 and f.BoundBox.ZMin > 0.01: worst = max(worst, 90 - math.degrees(math.acos(min(1, -nn.z))))
out.append(f"друк: {bb.XLength:.1f}×{bb.YLength:.1f}×{bb.ZLength:.1f}, купол на столі (верх z=0? {abs(s.BoundBox.ZMin) < 1e-6}), найкрутіше нависання {worst:.0f}°")
def sl(sh, n, dd): return [[[p.x, p.y, p.z] for p in w.discretize(Deflection=0.01)] for w in sh.slice(V(*n), dd)]
json.dump({k: {"main": sl(main, n, dd), "cov": sl(cover, n, dd)} for k, n, dd in
           (("top", (1,0,0), -45.85), ("bottom", (1,0,0), -30.35), ("left", (0,0,1), 3.9), ("right", (0,0,1), 3.9), ("mid", (1,0,0), -20.0))},
          open(os.path.join(os.path.expanduser("~/.cache/t5case"), "bat4sect.json"), "w"))
print("\n".join("@@ " + l for l in out))
