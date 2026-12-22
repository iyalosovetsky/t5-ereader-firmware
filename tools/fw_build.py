# PlatformIO pre-script: дані збірки для прошивки (include/fw_build.h, не в git).
#  • FW_BUILD — час збирання: за ним оновлення з домашнього сервера вирішує, чи збірка новіша (ota_update.cpp);
#  • FW_BUILD_NO — номер білда, +1 з кожною збіркою: показується у версії («v0.4.5.124»). Лічильник — у
#    .build_number у корені проєкту (теж не в git); якщо його немає — починаємо з кількості комітів.
import time, os, subprocess
Import("env")  # noqa: F821
root = env["PROJECT_DIR"]  # noqa: F821
counter = os.path.join(root, ".build_number")
try:
    no = int(open(counter).read().strip())
except (OSError, ValueError):
    try:
        no = int(subprocess.check_output(["git", "rev-list", "--count", "HEAD"], cwd=root).strip())
    except Exception:
        no = 0
no += 1
with open(counter, "w") as f:
    f.write(f"{no}\n")
path = os.path.join(env["PROJECT_INCLUDE_DIR"], "fw_build.h")  # noqa: F821
build = int(time.time())
with open(path, "w") as f:
    f.write(f"#pragma once\n// Згенеровано tools/fw_build.py — не редагувати\n#define FW_BUILD {build}UL\n"
            f"#define FW_BUILD_NO {no}\n"
            f"#define FW_BUILD_DATE \"{time.strftime('%Y-%m-%d %H:%M', time.localtime(build))}\"\n")
print(f"fw_build: білд {no}, {time.strftime('%Y-%m-%d %H:%M', time.localtime(build))}")
