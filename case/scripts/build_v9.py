import os; CASE = os.environ.get("T5CASE", os.path.join(os.getcwd(), "case"))   # тека case/ репозиторію
import FreeCAD as App, Part, Mesh, math, json
V = App.Vector
c7 = App.openDocument(os.path.join(CASE, "lilygo4.7V7.FCStd"))
z7 = App.openDocument(os.path.join(CASE, "lilygo4.7V7.FCStd"))
mainA = c7.getObject("main_V7").Shape.copy(); mainB = z7.getObject("main_V7").Shape.copy()
face3 = z7.getObject("face_V3_white").Shape.copy()
out = [f"основа V7 (з упорами) V={mainB.Volume:.1f}"]
src4 = App.openDocument(os.path.join(CASE, "lilygo4.7V4.FCStd")); src4.recompute()
main0 = src4.getObject("Body").Shape.copy()
main = main0.fuse(Part.makeBox(31.0 - 7.3, 6.6 - 2.0, 1.0, V(7.3, 2.0, 35.0)))      # як у V7, без упорів для плати
for x in (10.55, 18.85, 28.2):
    main = main.cut(Part.makeCylinder(1.9, 1.3, V(x, 4.0, 34.9)))
    main = main.cut(Part.makeBox(1.3, 2 * 2.45, 1.3, V(x - 0.65, 4.0 - 2.45, 34.9)))
    main = main.cut(Part.makeCylinder(2.45, 3.0, V(x, 4.0, 32.0)))
main = main.removeSplitter()
out.append(f"V9 основа = V7 без упорів: V={main.Volume:.1f}; різниця з V7 у кнопках: {main.common(Part.makeBox(30,10,5,V(5,0,31))).Volume - mainB.common(Part.makeBox(30,10,5,V(5,0,31))).Volume:+.4f}; V7 мінус V9 = {mainB.cut(main).Volume:.2f} мм³ (упори), V9 мінус V7 = {main.cut(mainB).Volume:.4f}")
YC, KB, RS = 4.0, 30.35, 1.65
RF, FT, FH = 2.3, 34.95, 0.9
KR, KWID = 2.15, 1.0
RFOOT, TFOOT = 2.4, 0.8      # ніжка-диск: накриває корпус кнопки з будь-якого боку
KNOBS = [("page", 10.55, 36.8, 0.4), ("boot", 18.85, 36.8, 0.4), ("reset", 28.2, 35.1, 0.15)]
def knob(x, top, ch):
    k = Part.makeCylinder(RS, top - KB, V(x, YC, KB))
    k = k.makeChamfer(ch, [e for e in k.Edges if abs(e.BoundBox.ZMin - top) < 1e-6 and abs(e.BoundBox.ZMax - top) < 1e-6])
    foot = Part.makeCylinder(RFOOT, TFOOT, V(x, YC, KB))
    foot = foot.makeChamfer(0.2, [e for e in foot.Edges if abs(e.BoundBox.ZMin - KB) < 1e-6 and abs(e.BoundBox.ZMax - KB) < 1e-6])
    fcone = Part.makeCone(RFOOT, RS, RFOOT - RS, V(x, YC, KB + TFOOT))           # плавний перехід ніжка→шток
    fl = Part.makeCylinder(RF, FH, V(x, YC, FT - FH))
    cone = Part.makeCone(RS, RF, RF - RS, V(x, YC, FT - FH - (RF - RS)))
    ktop = min(35.95, top)
    keys = Part.makeBox(KWID, 2 * KR, ktop - FT + 0.01, V(x - KWID / 2, YC - KR, FT - 0.01))
    return k.fuse(foot).fuse(fcone).fuse(fl).fuse(cone).fuse(keys).removeSplitter()
knobs = {n: knob(x, t, c) for n, x, t, c in KNOBS}
# рамка: біла V3 + упори як у V4, але вдвічі коротші вздовж краю (2 мм замість 4), висота та сама
stops = Part.makeBox(2.0, 1.8, 3.95, V(-47.0, 1.0, 29.75)).fuse(Part.makeBox(2.0, 1.8, 3.95, V(45.0, 1.0, 29.75)))
face = face3.fuse(stops).removeSplitter()
out.append(f"рамка V9 valid={face.isValid()} solids={len(face.Solids)} V={face.Volume:.1f} (V3 {face3.Volume:.1f}); ∩основа {face.common(main).Volume:.3f}")
out.append(f"основа V9 valid={main.isValid()} solids={len(main.Solids)} V={main.Volume:.1f}")
pcb = Part.makeBox(118.07, 1.2, 63.13, V(-59.03, 0.67, -33.6))
for dz in (0.0, 0.2, 0.25, 1.0):
    p = pcb.copy(); p.translate(V(0, 0, dz)); out.append(f"плата +{dz}: ∩рамка {p.common(face).Volume:.3f} ∩основа {p.common(main).Volume:.3f}")
# кнопка плати за моделлю LilyGo: корпус 4.6 вздовж краю, 1.82 від плати (y 1.87..3.69), виступає за край на 0.57
for n, x, top, ch in KNOBS:
    k = knobs[n]; b = k.BoundBox
    sw = Part.makeBox(4.6, 1.82, 0.57, V(x - 2.3, 1.87, 29.53))
    out.append(f"{n}: valid={k.isValid()} V={k.Volume:.1f} z {b.ZMin:.2f}..{b.ZMax:.2f} відносно поверхні {b.ZMax-36:+.2f}; ∩основа {k.common(main).Volume:.4f} ∩рамка {k.common(face).Volume:.4f} ∩корпус кнопки {k.common(sw).Volume:.4f}")
    foot = k.common(Part.makeBox(10, 10, 0.05, V(x - 5, YC - 5, KB + 0.3)))
    swf = Part.makeBox(4.6, 1.82, 0.05, V(x - 2.3, 1.87, KB + 0.3))
    out.append(f"   ніжка накриває корпус кнопки: {foot.common(swf).Area / swf.Area * 100 if swf.Area else 0:.0f}% площі (шток без ніжки: {Part.makeCylinder(RS, 0.05, V(x, YC, KB+0.3)).common(swf).Volume / swf.Volume * 100:.0f}%)")
    for dz in (0.3, 0.6, 0.8):
        kk = k.copy(); kk.translate(V(0, 0, -dz)); out.append(f"   натиснути {dz}: ∩основа {kk.common(main).Volume:.4f} ∩рамка {kk.common(face).Volume:.4f}")
    kk = k.copy(); kk.translate(V(0, 0, 0.1)); out.append(f"   вгору 0.1: ∩основа {kk.common(main).Volume:.4f} (>0 — не вийде назовні)")
    kk = k.copy(); kk.rotate(V(x, YC, 0), V(0, 0, 1), 10); out.append(f"   поворот 10°: ∩основа {kk.common(main).Volume:.4f}")
    worst = 0
    for i in range(0, 41):
        kk = k.copy(); kk.translate(V(0, 0, -i * 0.2)); worst = max(worst, kk.common(main).Volume, kk.common(face).Volume)
    out.append(f"   вставляння знизу 0…−8 мм: макс. перетин {worst:.4f}")
    worst = 0
    for f in k.Faces:
        u0, u1, v0, v1 = f.ParameterRange; nn = f.normalAt((u0 + u1) / 2, (v0 + v1) / 2)
        if nn.z < -0.01 and f.BoundBox.ZMin > KB + 0.01: worst = max(worst, 90 - math.degrees(math.acos(min(1, -nn.z))))
    out.append(f"   нависання стоячи {worst:.0f}°")
out.append(f"page∩boot {knobs['page'].common(knobs['boot']).Volume:.4f} boot∩reset {knobs['boot'].common(knobs['reset']).Volume:.4f}")
doc = App.newDocument("lilygo47V9")
for nm, sh in [("main_V9", main), ("face_V3_white", face3)] + [(f"knob_{n}", k) for n, k in knobs.items()]:
    o = doc.addObject("Part::Feature", nm); o.Shape = sh
doc.getObject("face_V3_white").Visibility = False
doc.saveAs(os.path.join(CASE, "lilygo4.7V9.FCStd"))
def stl(s, fn, up):
    s = s.copy()
    if up: b = s.BoundBox; s.translate(V(-(b.XMin + b.XMax) / 2, -(b.YMin + b.YMax) / 2, -b.ZMin))
    m = Mesh.Mesh(); m.addFacets(s.tessellate(0.005)); m.write(os.path.join(CASE, "") + fn)
stl(knobs["page"], "lilygo4.7V9-knob-page-x2.stl", True); stl(knobs["reset"], "lilygo4.7V9-knob-reset.stl", True)
stl(face, "lilygo4.7V9-face.stl", False); stl(main, "lilygo4.7V9-main.stl", False)
def sl(s, n, dd): return [[[p.x, p.y, p.z] for p in w.discretize(Deflection=0.01)] for w in s.slice(V(*n), dd)]
sw = sum((sl(Part.makeBox(4.6, 1.82, 0.57, V(x - 2.3, 1.87, 29.53)), (1,0,0), x) for _, x, _, _ in KNOBS[:1]), [])
json.dump({"y3": {"main": sl(main, (0,1,0), 3.0), "knob": sum((sl(k, (0,1,0), 3.0) for k in knobs.values()), []),
                  "sw": sum((sl(Part.makeBox(4.6, 1.82, 0.57, V(x - 2.3, 1.87, 29.53)), (0,1,0), 3.0) for _, x, _, _ in KNOBS), []),
                  "pcb": sl(pcb, (0,1,0), 1.2)},
           "x1055": {"main": sl(main, (1,0,0), 10.55), "face": sl(face, (1,0,0), 10.55), "knob": sl(knobs["page"], (1,0,0), 10.55), "sw": sw, "pcb": sl(pcb, (1,0,0), 10.55)},
           "x46": {"face": sl(face, (1,0,0), -46.0), "main": sl(main, (1,0,0), -46.0), "pcb": sl(pcb, (1,0,0), -46.0)}},
          open(os.path.join(CASE, "v9sect.json"), "w"))
print("\n".join("@@ " + l for l in out))
