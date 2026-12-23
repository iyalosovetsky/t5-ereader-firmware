#!/usr/bin/env python3
"""Перевірка обліку акумулятора (src/battery.cpp) на комп'ютері: справжній код із заглушками Arduino.
  run.py [журнал.csv]   — сценарії (RST, заміна акумулятора, зарядка від мережі, хибна тривога) і, якщо дано,
                          прогін журналу /books/.battery.csv з картки (з оновленнями годинника 'k' кожні 10 хв сну).
Кожне пробудження — окремий запуск harness: статичні змінні губляться, як у глибокому сні; NVS і RTC — у файлі стану."""
import csv, os, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
TMP = tempfile.mkdtemp(prefix="battest-", dir=os.path.expanduser("~/.cache"))
BIN = os.path.join(TMP, "harness")
subprocess.check_call(["g++", "-std=c++17", "-O1", "-w", "-I" + HERE + "/stubs", "-I" + HERE + "/../../src", "-o", BIN, HERE + "/harness.cpp"])
MODE = ["розр", "ЗАР", "ПОВН"]

class Dev:
    def __init__(self, name): self.state = os.path.join(TMP, name + ".state"); self.rows = []
    def boot(self, reset, events):
        """events: (epoch, mV, usb, подія, wifi[, clock0]) — одне пробудження"""
        out = subprocess.check_output([BIN, self.state, reset] + [",".join(str(x) for x in e) for e in events], text=True)
        for l in out.splitlines():
            if l.startswith("EV "):
                f = l.split(" ", 9)
                self.rows.append(dict(t=int(f[1]), ev=f[2], mv=int(f[3]), mode=int(f[4]), d10=int(f[5]), base=float(f[6]), rate=int(f[7]), blend=int(f[8]), line=f[9]))
            elif l.startswith("LOG"): self.rows.append(dict(log=l[4:]))
        return [r for r in self.rows if "ev" in r][-1]
    def show(self, every=1):
        import time
        for i, r in enumerate(x for x in self.rows):
            if "log" in r: print("      " + r["log"]); continue
            if i % every and every > 1: continue
            print(f"  {time.strftime('%m-%d %H:%M', time.localtime(r['t']))} {r['ev']} {r['mv']} {MODE[r['mode']]:4} база {r['base']:5.1f} темп {r['rate']:3}/{r['blend']:3} → {r['line']}")

ok = True
def check(cond, what):
    global ok; ok &= bool(cond); print(("  ✓ " if cond else "  ✗ ПОМИЛКА: ") + what)

T = 1798000000
def sleep_k(d, t, n, mv, step=0):          # n оновлень годинника в сні, по одному пробудженню
    for i in range(n):
        t += 600; mv += step; r = d.boot("D", [(t, int(mv), 0, "k", 0)])
    return t, mv, r

print("1. Розряд і кнопка RST: база лишається, прогноз є з першої хвилини")
d = Dev("rst"); r = d.boot("D", [(T, 4000, 0, "b", 0)])
check(r["mode"] == 0 and r["d10"] > 0, f"одразу після першого виміру: {r['line']}")
t, mv, r = sleep_k(d, T, 60, 4000, -0.25)                       # 10 годин сну, −15 мВ
base = r["base"]
r = d.boot("P", [(t + 60, 3980, 0, "b", 0), (t + 120, 3965, 0, "a", 0), (t + 180, 3960, 0, "s", 0)])   # RST (POWERON), годинник іде
check(r["base"] == base and r["mode"] == 0 and r["d10"] > 0, f"після RST база та сама ({r['base']} %), {r['line']}")
t, mv, r = sleep_k(d, t + 180, 6, 3984, 0)                      # у сні напруга відновилась на +24 мВ проти «наяву»
check(r["base"] == base and r["mode"] == 0, f"відновлення напруги після навантаження не читається як зарядка: режим {MODE[r['mode']]}, база {r['base']}")

print("2. Заміна акумулятора: годинник плати зупинився → облік заново")
r = d.boot("P", [(t + 700, 4100, 0, "b", 0, 1), (t + 760, 4090, 0, "a", 1)])      # старт без часу, потім час із мережі
check(r["base"] != base and r["mode"] == 0 and r["d10"] > 0, f"база скинута (стала {r['base']}), {r['line']}")

print("3. Комп'ютер на USB і назад")
d = Dev("usb"); d.boot("D", [(T, 3900, 0, "b", 0)]); t, mv, r = sleep_k(d, T, 12, 3900, -0.3)
r = d.boot("D", [(t + 60, 3950, 1, "b", 0), (t + 120, 4010, 1, "a", 0)])
check(r["mode"] == 1 and r["d10"] < 0, f"на USB: {r['line']}")
r = d.boot("D", [(t + 3600, 4120, 1, "b", 0), (t + 3660, 4040, 0, "a", 0)])
check(r["mode"] == 0 and r["d10"] > 0, f"від'єднали: {r['line']}")
t, mv, r = sleep_k(d, t + 3660, 4, 4035, -0.5)
check(r["base"] > 80, f"нова база через 30 хв спокою: {r['base']} %, {r['line']}")

print("4. Зарядка від мережі у сні (комп'ютера немає), потім зняли")
d = Dev("wall"); d.boot("D", [(T, 3850, 0, "b", 0)]); t, mv, r = sleep_k(d, T, 6, 3850, -0.3)
t, mv, r = sleep_k(d, t, 1, 3990, 0)                              # поставили: +140 мВ
check(r["mode"] == 1, f"стрибок +140 мВ: {r['line']}")
t, mv, r = sleep_k(d, t, 12, 3990, 18)                            # 2 год росте до 4,2 В
t, mv, r = sleep_k(d, t, 8, 4236, 0)
check(r["mode"] == 2, f"на 4,2 В понад 45 хв: {r['line']}")
t, mv, r = sleep_k(d, t, 1, 4170, 0)                              # зняли: −66 мВ
check(r["mode"] == 0 and r["d10"] > 0, f"зняли з зарядки: {r['line']}")
t, mv, r = sleep_k(d, t, 5, 4165, -1)
check(r["base"] > 90, f"нова база після 30 хв: {r['base']} %")

print("5. Повільна зарядка у сні без стрибка (+6 мВ за 10 хв): видно за ростом напруги у спокої на 35 мВ")
d = Dev("slow"); d.boot("D", [(T, 3850, 0, "b", 0)]); t, mv, r = sleep_k(d, T, 6, 3850, -0.3)
t, mv, r = sleep_k(d, t, 8, mv, 6)
check(r["mode"] == 1, f"режим {MODE[r['mode']]} ({r['line']})")

print("6. Шум напруги: +22 мВ у спокої, Wi-Fi просадив і відпустив — режим і база ті самі")
d = Dev("noise"); d.boot("D", [(T, 3900, 0, "b", 0)]); t, mv, r = sleep_k(d, T, 30, 3900, -0.3); base = r["base"]
t, mv, r = sleep_k(d, t, 1, 3900 - 9 + 22, 0)
check(r["mode"] == 0 and r["base"] == base, f"+22 мВ: режим {MODE[r['mode']]}, база {r['base']}")
r = d.boot("D", [(t + 60, 3880, 0, "b", 1), (t + 120, 3850, 0, "a", 1), (t + 400, 3895, 0, "a", 0), (t + 460, 3893, 0, "s", 0)])
check(r["mode"] == 0 and r["base"] == base, f"Wi-Fi −40 мВ і назад: режим {MODE[r['mode']]}, база {r['base']}, {r['line']}")

print("7. Хибна тривога наяву: стрибок +45 мВ між вимірами під навантаженням — на першому ж вимірі у спокої назад, база та сама")
d = Dev("false"); d.boot("D", [(T, 3900, 0, "b", 0)]); t, mv, r = sleep_k(d, T, 30, 3900, -0.3); base = r["base"]
r = d.boot("D", [(t + 60, 3888, 0, "b", 0), (t + 120, 3850, 0, "a", 0), (t + 180, 3895, 0, "a", 0), (t + 240, 3893, 0, "s", 0)])
check(r["mode"] == 1, f"+45 мВ наяву: {r['line']}")
t, mv, r = sleep_k(d, t + 240, 1, 3896, 0)
check(r["mode"] == 0 and r["base"] == base and r["d10"] > 0, f"через 10 хв у сні: режим {MODE[r['mode']]}, база {r['base']} (була {base}), {r['line']}")

if len(sys.argv) > 1:
    print("8. Журнал з картки (між сном і стартом — оновлення годинника кожні 10 хв, напруга як на наступному старті +8 мВ)")
    rows = list(csv.DictReader(open(sys.argv[1])))
    d = Dev("journal"); boots = []; 
    for r in rows:
        e = (int(r["epoch"]), int(r["mV"]), int(r["usb"]), r["event"], 0)
        if r["event"] == "b" or not boots: boots.append([e])
        else: boots[-1].append(e)
    for i, b in enumerate(boots):
        d.boot("D", b)
        if i + 1 < len(boots) and b[-1][3] == "s":
            t = b[-1][0]; nxt = boots[i + 1][0]
            while t + 600 < nxt[0]: t += 600; d.boot("D", [(t, nxt[1] + 8, 0, "k", 0)])
    d.show()
    ev = [x for x in d.rows if "ev" in x and x["mode"] == 0]
    check(all(x["d10"] > 0 for x in ev), f"прогноз є в усіх {len(ev)} вимірах на акумуляторі; від {min(x['d10'] for x in ev)/10} до {max(x['d10'] for x in ev)/10} дн.")
print("УСЕ ПРОЙДЕНО" if ok else "НЕ ПРОЙДЕНО")
import shutil; shutil.rmtree(TMP)
sys.exit(0 if ok else 1)
