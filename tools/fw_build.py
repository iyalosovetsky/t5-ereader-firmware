# PlatformIO pre-script: номер збірки (час збирання) для оновлень із домашнього сервера (ota_update.cpp)
import time, os
Import("env")  # noqa: F821
path = os.path.join(env["PROJECT_INCLUDE_DIR"], "fw_build.h")  # noqa: F821
build = int(time.time())
with open(path, "w") as f:
    f.write(f"#pragma once\n// Згенеровано tools/fw_build.py — не редагувати\n#define FW_BUILD {build}UL\n"
            f"#define FW_BUILD_DATE \"{time.strftime('%Y-%m-%d %H:%M', time.localtime(build))}\"\n")
