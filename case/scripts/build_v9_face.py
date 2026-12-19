import os; CASE = os.environ.get("T5CASE", os.path.join(os.getcwd(), "case"))   # тека case/ репозиторію
import FreeCAD as App, Part, Mesh
V = App.Vector
d = App.openDocument(os.path.join(CASE, "lilygo4.7V9.FCStd"))
face3 = d.getObject("face_V3_white").Shape.copy(); main = d.getObject("main_V9").Shape
face = face3.fuse(Part.makeBox(2.0, 1.8, 3.95, V(-47.0, 1.0, 29.75))).fuse(Part.makeBox(2.0, 1.8, 3.95, V(45.0, 1.0, 29.75))).removeSplitter()
o = d.addObject("Part::Feature", "face_V9"); o.Shape = face; d.getObject("face_V3_white").Visibility = False
ks = [d.getObject(f"knob_{n}").Shape for n in ("page", "boot", "reset")]
print(f"@@ face_V9 valid={face.isValid()} solids={len(face.Solids)} ∩основа {face.common(main).Volume:.3f} ∩штовхачі {sum(face.common(k).Volume for k in ks):.4f}")
pcb = Part.makeBox(118.07, 1.2, 63.13, V(-59.03, 0.67, -33.6))
for dz in (0.0, 0.2, 0.25):
    p = pcb.copy(); p.translate(V(0, 0, dz)); print(f"@@ плата +{dz}: ∩рамка {p.common(face).Volume:.3f}")
d.save()
m = Mesh.Mesh(); m.addFacets(face.tessellate(0.005)); m.write(os.path.join(CASE, "lilygo4.7V9-face.stl"))
