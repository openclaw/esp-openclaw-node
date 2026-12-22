#!/usr/bin/env python3
"""Exercise the production reader lifecycle with controllable SDK transports."""

import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
from cli_args import nonblank_path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=nonblank_path, required=True)
    args = parser.parse_args()
    tests = Path(__file__).resolve().parent
    root = tests.parents[2]
    with tempfile.TemporaryDirectory(prefix="dial-reader-") as directory:
        work = Path(directory)
        (work / "freertos").mkdir()
        (work / "esp_err.h").write_text("""#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_RESPONSE 0x108
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_TIMEOUT 0x107
""")
        (work / "freertos/FreeRTOS.h").write_text("""#pragma once
#include <stdint.h>
typedef void *TaskHandle_t;
typedef void *SemaphoreHandle_t;
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(n) (n)
#define pdTRUE 1
#define pdPASS 1
""")
        (work / "freertos/task.h").write_text("""#pragma once
#include "FreeRTOS.h"
int xTaskCreate(void (*fn)(void *), const char *, uint32_t, void *, int, TaskHandle_t *);
uint32_t ulTaskNotifyTake(int, uint32_t);
void xTaskNotifyGive(TaskHandle_t);
void vTaskDelay(uint32_t);
""")
        (work / "freertos/semphr.h").write_text("""#pragma once
#include "FreeRTOS.h"
SemaphoreHandle_t xSemaphoreCreateMutex(void);
void xSemaphoreTake(SemaphoreHandle_t, uint32_t);
void xSemaphoreGive(SemaphoreHandle_t);
void vSemaphoreDelete(SemaphoreHandle_t);
""")
        (work / "esp_timer.h").write_text("""#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef struct fake_timer *esp_timer_handle_t;
typedef struct { void (*callback)(void *); void *arg; const char *name; } esp_timer_create_args_t;
int64_t esp_timer_get_time(void);
esp_err_t esp_timer_create(const esp_timer_create_args_t *, esp_timer_handle_t *);
esp_err_t esp_timer_start_once(esp_timer_handle_t, uint64_t);
esp_err_t esp_timer_stop(esp_timer_handle_t);
""")
        (work / "esp_random.h").write_text("#pragma once\n#include <stddef.h>\nvoid esp_fill_random(void *, size_t);\n")
        (work / "esp_log.h").write_text('''#pragma once
#ifdef CAPTURE_DEVICE_DIAGNOSTICS
void test_log_warning(const char *, ...);
#define ESP_LOGW(tag, format, ...) test_log_warning(format, ##__VA_ARGS__)
#else
#include <stdio.h>
#define ESP_LOGW(tag, format, ...) fprintf(stderr, format "\\n", ##__VA_ARGS__)
#endif
''')
        directory = root / "components/esp-openclaw-directory"
        chat = root / "components/esp-openclaw-chat"
        binary = work / "reader-test"
        cjson_object = work / "cjson.o"
        subprocess.run(["cc", "-std=gnu11", "-g", "-fsanitize=address,undefined",
                        "-Wno-deprecated-declarations", "-c", str(args.cjson_dir / "cJSON.c"),
                        "-o", str(cjson_object)], check=True)
        compiler = [
            "cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-g",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
            "-I", str(root / "components/esp-openclaw-node/include"),
            "-I", str(directory / "include"), "-I", str(args.cjson_dir),
        ]
        subprocess.run([
            *compiler, "-DCAPTURE_DEVICE_DIAGNOSTICS",
            "-I", str(work), "-I", str(tests.parent / "main"),
            "-I", str(root / "components/esp-openclaw-reader/include"),
            "-I", str(root / "components/esp-openclaw-node/private_include"),
            "-I", str(chat / "include"), str(tests / "test_dial_reader.c"),
            str(root / "components/esp-openclaw-reader/esp_openclaw_reader.c"), str(directory / "esp_openclaw_directory.c"),
            str(root / "components/esp-openclaw-node/src/esp_openclaw_node_handshake.c"),
            str(directory / "esp_openclaw_devices.c"), str(chat / "src/esp_openclaw_chat.c"),
            str(directory / "esp_openclaw_identify.c"), str(directory / "esp_openclaw_device_control.c"),
            str(cjson_object), "-lm", "-o", str(binary),
        ], check=True)
        subprocess.run([str(binary)], check=True)
        for case in (
            "small-pages", "compact-pages", "compact-snapshots", "compact-snapshot-failure",
            "bootstrap", "identify", "text-draft", "restore", "restore-denied", "restore-missing",
            "restore-retry", "restore-cancel", "restore-uri",
        ):
            subprocess.run([str(binary), case], check=True)

        control = str(directory / "esp_openclaw_device_control.c")
        for name, extra in (
            ("directory", []),
            ("device_control", [control]),
            ("identify", [
                "-I", str(work), "-I", str(root / "components/esp-openclaw-node/private_include"),
                str(directory / "esp_openclaw_identify.c"),
                str(root / "components/esp-openclaw-node/src/esp_openclaw_node_handshake.c"),
                control,
            ]),
        ):
            test = work / f"{name}-test"
            subprocess.run([
                *compiler, *extra, str(directory / "esp_openclaw_directory.c"),
                str(directory / f"tests/test_{name}.c"), str(cjson_object), "-lm", "-o", str(test),
            ], check=True)
            subprocess.run([str(test)], check=True)


if __name__ == "__main__":
    main()
