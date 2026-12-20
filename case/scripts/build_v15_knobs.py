# V15: GPIO21/BOOT — розміром як RESET V14 (зовні на 1.0 мм коротші за V12, виступ 1.1 мм: V12 «занадто випирали»),
# RESET — ще на 0.5 мм коротший (виступ 0.6 мм); зовнішні кінці заокруглені (R 0.8 замість фаски 0.2).
# V14: RESET — такий самий, як GPIO21/BOOT V12, але зовні на 1.0 мм коротший (у V13 було 1.5).
# V12: штовхач GPIO21/BOOT — V11, перевернутий так, як його поставив власник (короткий кінець зі шпонками всередину,
# довгий — назовні), зовнішня частина на 0.7 мм коротша і Ø3.6 замість Ø3.3. RESET — без змін з V11.
import os; CASE = os.environ.get("T5CASE", os.path.join(os.getcwd(), "case"))
import FreeCAD as App, Part, Mesh, math
V = App.Vector
d = App.openDocument(os.path.join(CASE, "lilygo4.7V11.FCStd"))
main = d.getObject("main_V9").Shape.copy(); face = d.getObject("face_V9").Shape.copy()
YC, RH = 4.0, 1.9                 # центр і радіус отвору у стінці (z 35..36)
RF, FH = 2.3, 0.9                 # манжета
RO = 1.8                          # зовнішній шток (було 1.65)
LO = 3.5                          # від манжети до зовнішнього кінця, з конусом (було 4.2)
RI, LI, CI = 1.65, 2.85, 0.4      # внутрішній кінець: радіус, довжина від манжети, фаска на торці (як у V11)
KR, KW, KH = 2.15, 1.0, 1.0       # шпонки при манжеті
ZF = 35.0 - (RF - RH)             # верх манжети: конус торкається краю отвору на z=35
RT = 0.8                          # V15: радіус заокруглення зовнішнього кінця
def knob(x, lo=None):
    LO_ = LO if lo is None else lo
    fl = Part.makeCylinder(RF, FH, V(x, YC, ZF - FH))
    cone = Part.makeCone(RF, RO, RF - RO, V(x, YC, ZF))
    outer = Part.makeCylinder(RO, LO_ - (RF - RO), V(x, YC, ZF + RF - RO))
    top = ZF + LO_
    outer = outer.makeFillet(RT, [e for e in outer.Edges if abs(e.BoundBox.ZMin - top) < 1e-6 and abs(e.BoundBox.ZMax - top) < 1e-6])
    zb = ZF - FH - LI
    inner = Part.makeCylinder(RI, LI + 0.01, V(x, YC, zb))
    inner = inner.makeChamfer(CI, [e for e in inner.Edges if abs(e.BoundBox.ZMin - zb) < 1e-6 and abs(e.BoundBox.ZMax - zb) < 1e-6])
    keys = Part.makeBox(KW, 2 * KR, KH + 0.01, V(x - KW / 2, YC - KR, ZF - FH - KH))
    return fl.fuse(cone).fuse(outer).fuse(inner).fuse(keys).removeSplitter()
page = knob(10.55, LO - 1.0)
reset = knob(28.2, LO - 1.5)
knobs = {"page": page, "boot": knob(18.85, LO - 1.0), "reset": reset}
out = []
for n, x in (("page", 10.55), ("boot", 18.85), ("reset", 28.2)):
    k = knobs[n]; b = k.BoundBox
    kk = k.copy(); kk.translate(V(0, 0, -0.02))
    out.append(f"{n}: valid={k.isValid()} V={k.Volume:.1f} z {b.ZMin:.2f}..{b.ZMax:.2f}, виступ {b.ZMax-36:+.2f}, всередину до z {b.ZMin:.2f}; ∩основа (−0.02) {kk.common(main).Volume:.4f} ∩рамка {k.common(face).Volume:.4f}")
    for dz in (0.3, 0.6, 0.8):
        kk = k.copy(); kk.translate(V(0, 0, -dz)); out.append(f"   натиснути {dz}: ∩основа {kk.common(main).Volume:.4f} ∩рамка {kk.common(face).Volume:.4f}")
    kk = k.copy(); kk.translate(V(0, 0, 0.05)); out.append(f"   вгору 0.05: ∩основа {kk.common(main).Volume:.4f} (>0 — не вийде назовні)")
    sec = k.common(Part.makeBox(10, 10, 0.01, V(x - 5, YC - 5, 35.5)))
    out.append(f"   у стінці (z 35.5): шток Ø{sec.BoundBox.XLength:.2f}, отвір Ø{2*RH:.2f}, зазор на бік {RH - sec.BoundBox.XLength/2:.2f}")
    worst = 0
    for i in range(0, 41):
        kk = k.copy(); kk.translate(V(0, 0, -0.02 - i * 0.2)); worst = max(worst, kk.common(main).Volume, kk.common(face).Volume)
    out.append(f"   вставляння зсередини (0…−8 мм): макс. перетин {worst:.4f}")
    worst = 0
    pk = k.copy(); pk.rotate(V(x, YC, 0), V(1, 0, 0), 180); pb = pk.BoundBox; pk.translate(V(0, 0, -pb.ZMin))
    vv, ff = pk.tessellate(0.01)
    for a, b2, c in ff:                       # друк: зовнішнім кінцем на столі; перший шар 0.2 мм не рахуємо
        p0, p1, p2 = vv[a], vv[b2], vv[c]
        if min(p0.z, p1.z, p2.z) < 0.2: continue
        nn = (p1 - p0).cross(p2 - p0)
        if nn.Length < 1e-12: continue
        nn.normalize()
        if nn.z < -0.01: worst = max(worst, math.degrees(math.acos(min(1, -nn.z))) and 90 - math.degrees(math.acos(min(1, -nn.z))))
    out.append(f"   нависання при друці зовнішнім кінцем на столі (вище першого шару 0.2): {worst:.0f}° від вертикалі")
out.append(f"page∩boot {knobs['page'].common(knobs['boot']).Volume:.4f} boot∩reset {knobs['boot'].common(reset).Volume:.4f}")
doc = App.newDocument("lilygo47V15")
for nm, sh in [("main_V9", main), ("face_V9", face)] + [(f"knob_{n}", k) for n, k in knobs.items()]:
    o = doc.addObject("Part::Feature", nm); o.Shape = sh
doc.saveAs(os.path.join(CASE, "lilygo4.7V15.FCStd"))
def stl(s, fn, flip):
    s = s.copy()
    if flip: s.rotate(V(0, YC, 0), V(1, 0, 0), 180)      # зовнішнім кінцем на стіл
    b = s.BoundBox; s.translate(V(-(b.XMin + b.XMax) / 2, -(b.YMin + b.YMax) / 2, -b.ZMin))
    m = Mesh.Mesh(); m.addFacets(s.tessellate(0.005)); m.write(os.path.join(CASE, fn))
stl(page, "lilygo4.7V15-knob-page-x2.stl", True)
stl(reset, "lilygo4.7V15-knob-reset.stl", True)
print("\n".join("@@ " + l for l in out))
