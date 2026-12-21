# Основа V10 = V9 із закритим вікном під 40-контактний роз'єм (власник його відкусив).
# Вікно piHeader у V3/V4: наскрізь через спинку, X −35.4..17.6, Z −32..−26, y 7.6..10. Мале вікно X −59.5..−57.1 лишається.
import os; CASE = os.environ.get("T5CASE", os.path.join(os.getcwd(), "case"))
import FreeCAD as App, Part, Mesh, json
V = App.Vector
d9 = App.openDocument(os.path.join(CASE, "lilygo4.7V9.FCStd"))
main9 = d9.getObject("main_V9").Shape.copy(); face = d9.getObject("face_V9").Shape.copy()
d15 = App.openDocument(os.path.join(CASE, "lilygo4.7V15.FCStd"))
knobs = [o.Shape.copy() for o in d15.Objects if o.Name.startswith("knob_")]
dc = App.openDocument(os.path.join(CASE, "lilygo4.7-batcover-V4.FCStd"))
cover = dc.getObject("batCover_V4").Shape.copy()
plug = Part.makeBox(17.6 + 35.4, 10.0 - 7.6, 6.0, V(-35.4, 7.6, -32.0))
out = [f"вікно до закриття: ∩основа V9 {plug.common(main9).Volume:.3f} (має бути 0 — порожньо)"]
main = main9.fuse(plug).removeSplitter()
out.append(f"основа V10 valid={main.isValid()} solids={len(main.Solids)} V={main.Volume:.1f} (V9 {main9.Volume:.1f}, +{main.Volume - main9.Volume:.1f}, вікно {plug.Volume:.1f})")
out.append(f"∩рамка V9 {main.common(face).Volume:.4f}; ∩штовхачі V15 {sum(main.common(k).Volume for k in knobs):.4f} ({len(knobs)} шт.)")
out.append(f"∩кришка акумулятора V4 {main.common(cover).Volume:.4f} (V9: {main9.common(cover).Volume:.4f} — натяг гачків)")
# спинка рівна: на y=10 у вікні суцільна поверхня, грані у вікні не стирчать
f10 = [f for f in main.Faces if abs(f.BoundBox.YMin - 10) < 1e-6 and abs(f.BoundBox.YMax - 10) < 1e-6 and f.BoundBox.ZMin < -26 and f.BoundBox.ZMax > -32 and f.BoundBox.XMin < 17 and f.BoundBox.XMax > -35]
out.append(f"граней спинки (y=10), що накривають колишнє вікно: {len(f10)}; площа {sum(f.Area for f in f10):.0f} мм²")
pcb = Part.makeBox(118.07, 1.2, 63.13, V(-59.03, 0.67, -33.6))
out.append(f"плата ∩ основа V10 {pcb.common(main).Volume:.3f}")
doc = App.newDocument("lilygo47V10main")
for nm, sh in [("main_V10", main), ("face_V9", face), ("batCover_V4", cover)] + [(f"knob{i}", k) for i, k in enumerate(knobs)]:
    o = doc.addObject("Part::Feature", nm); o.Shape = sh
doc.saveAs(os.path.join(CASE, "lilygo4.7V10-main.FCStd"))
m = Mesh.Mesh(); m.addFacets(main.tessellate(0.005)); m.write(os.path.join(CASE, "lilygo4.7V10-main.stl"))
def sl(s, n, dd): return [[[p.x, p.y, p.z] for p in w.discretize(Deflection=0.01)] for w in s.slice(V(*n), dd)]
json.dump({"y9": {"v9": sl(main9, (0,1,0), 9.0), "v10": sl(main, (0,1,0), 9.0)}}, open(os.path.join(os.path.expanduser("~/.cache/t5case"), "v10main.json"), "w"))
print("\n".join("@@ " + l for l in out))
