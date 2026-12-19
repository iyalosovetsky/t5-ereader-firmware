import os; CASE = os.environ.get("T5CASE", os.path.join(os.getcwd(), "case"))   # тека case/ репозиторію
import FreeCAD as App, Part, Mesh, math
V = App.Vector
d = App.openDocument(os.path.join(CASE, "lilygo4.7V9.FCStd"))
main = d.getObject("main_V9").Shape.copy(); face = d.getObject("face_V9").Shape.copy()
YC, KB, RS = 4.0, 29.85, 1.65   # V10/V11: низ на 0.5 мм нижче, ніж у V8 (V8 провалювався всередину)
RF, FT = 2.3, 34.95          # манжета: радіус (камера 2.45, отвір 1.9 → зачеп 0.4) і верх (стінка знизу на 35.0)
FH = 0.9                     # товщина циліндричної частини манжети
KR, KWID = 2.15, 1.0         # шпонки в пазах (паз ±2.45, ширина 1.3)
# V11: GPIO21/BOOT зовні на 1 мм вищі, ніж у V10 (виступ 1.8)
KNOBS = [("page", 10.55, 37.8, 0.4), ("boot", 18.85, 37.8, 0.4), ("reset", 28.2, 35.6, 0.15)]
out = []
def knob(x, top, ch):
    k = Part.makeCylinder(RS, top - KB, V(x, YC, KB))
    k = k.makeChamfer(ch, [e for e in k.Edges if abs(e.BoundBox.ZMin - top) < 1e-6 and abs(e.BoundBox.ZMax - top) < 1e-6])
    k = k.makeChamfer(0.2, [e for e in k.Edges if abs(e.BoundBox.ZMin - KB) < 1e-6 and abs(e.BoundBox.ZMax - KB) < 1e-6])
    fl = Part.makeCylinder(RF, FH, V(x, YC, FT - FH))
    cone = Part.makeCone(RS, RF, RF - RS, V(x, YC, FT - FH - (RF - RS)))   # 45° під манжетою — друк стоячи без підтримок
    keys = Part.makeBox(KWID, 2 * KR, min(35.95, top) - FT + 0.01, V(x - KWID / 2, YC - KR, FT - 0.01))  # шпонки вздовж y у пазах, до 35.95
    return k.fuse(fl).fuse(cone).fuse(keys).removeSplitter()
knobs = {n: knob(x, t, c) for n, x, t, c in KNOBS}
for n, x, top, ch in KNOBS:
    k = knobs[n]; b = k.BoundBox
    out.append(f"{n}: valid={k.isValid()} V={k.Volume:.1f} z {b.ZMin:.2f}..{b.ZMax:.2f} виступ {b.ZMax-36:+.2f}; ∩основа {k.common(main).Volume:.4f} ∩рамка {k.common(face).Volume:.4f}")
    for dz in (0.3, 0.6, 0.8):
        kk = k.copy(); kk.translate(V(0, 0, -dz)); out.append(f"   натиснути {dz}: ∩основа {kk.common(main).Volume:.4f} ∩рамка {kk.common(face).Volume:.4f}")
    kk = k.copy(); kk.translate(V(0, 0, 0.1)); out.append(f"   вгору 0.1: ∩основа {kk.common(main).Volume:.4f} (>0 — тримає)")
    kk = k.copy(); kk.translate(V(0, 0, 1.5)); out.append(f"   вгору 1.5: ∩основа {kk.common(main).Volume:.3f}")
    for ang in (5, 10, 90):
        kk = k.copy(); kk.rotate(V(x, YC, 0), V(0, 0, 1), ang); out.append(f"   поворот {ang}°: ∩основа {kk.common(main).Volume:.4f} (>0 — не провертається)")
    worst = 0
    for i in range(0, 41):
        dz = -i * 0.2; kk = k.copy(); kk.translate(V(0, 0, dz)); worst = max(worst, kk.common(main).Volume, kk.common(face).Volume)
    out.append(f"   шлях вставляння знизу (0…−8 мм): макс. перетин {worst:.4f}")
    worst = 0
    for f in k.Faces:
        u0, u1, v0, v1 = f.ParameterRange; nn = f.normalAt((u0 + u1) / 2, (v0 + v1) / 2)
        if nn.z < -0.01 and f.BoundBox.ZMin > KB + 0.01: worst = max(worst, 90 - math.degrees(math.acos(min(1, -nn.z))))
    out.append(f"   найкрутіше нависання стоячи {worst:.0f}° від вертикалі")
# сусідні манжети не торкаються
out.append(f"page∩boot {knobs['page'].common(knobs['boot']).Volume:.4f}, boot∩reset {knobs['boot'].common(knobs['reset']).Volume:.4f}")
doc = App.newDocument("lilygo47V11")
for nm, sh in [("main_V9", main), ("face_V9", face)] + [(f"knob_{n}", k) for n, k in knobs.items()]:
    o = doc.addObject("Part::Feature", nm); o.Shape = sh
doc.saveAs(os.path.join(CASE, "lilygo4.7V11.FCStd"))
def stl(s, fn):
    s = s.copy(); b = s.BoundBox; s.translate(V(-(b.XMin + b.XMax) / 2, -(b.YMin + b.YMax) / 2, -b.ZMin))
    m = Mesh.Mesh(); m.addFacets(s.tessellate(0.005)); m.write(os.path.join(CASE, fn))
stl(knobs["page"], "lilygo4.7V11-knob-page-x2.stl"); stl(knobs["reset"], "lilygo4.7V11-knob-reset.stl")
import json
def sl(s, n, dd): return [[[p.x, p.y, p.z] for p in w.discretize(Deflection=0.01)] for w in s.slice(V(*n), dd)]
json.dump({"y4": {"main": sl(main, (0,1,0), 4.0), "knob": sum((sl(k, (0,1,0), 4.0) for k in knobs.values()), [])},
           "x1055": {"main": sl(main, (1,0,0), 10.55), "knob": sl(knobs["page"], (1,0,0), 10.55)}},
          open(os.path.join(CASE, "v11sect.json"), "w"))
print("\n".join("@@ " + l for l in out))
sw = lambda x: Part.makeBox(4.6, 1.82, 0.57, V(x - 2.3, 1.87, 29.53))
print("\n".join(f"@@ {n}: ∩корпус кнопки за моделлю LilyGo {knobs[n].common(sw(x)).Volume:.3f}" for n, x, _, _ in KNOBS))
