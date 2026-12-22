#!/usr/bin/env python3
"""Render the real room UI with LVGL, without ESP-IDF, networking, or hardware."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
from cli_args import nonblank_path


SDK_HEADERS = {
    "esp_wifi.h": "typedef struct { int unused; } wifi_ap_record_t;",
    "esp_err.h": """
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_ARG 1
#define ESP_ERR_INVALID_STATE 2
#define ESP_ERR_TIMEOUT 3
#define ESP_ERR_NO_MEM 4
#define ESP_ERR_INVALID_RESPONSE 5
#define ESP_ERR_INVALID_SIZE 6
""",
    "esp_codec_dev.h": "typedef void *esp_codec_dev_handle_t;",
    "esp_check.h": "",
    "esp_heap_caps.h": """
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
void *heap_caps_malloc(size_t, unsigned);
void *heap_caps_aligned_alloc(size_t, size_t, unsigned);
void heap_caps_free(void *);
""",
    "esp_log.h": """
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) ((void)(tag))
""",
    "esp_timer.h": """
#include <stdint.h>
#include "esp_err.h"
typedef struct ui_timer *esp_timer_handle_t;
typedef struct { void (*callback)(void *); void *arg; const char *name; } esp_timer_create_args_t;
esp_err_t esp_timer_create(const esp_timer_create_args_t *, esp_timer_handle_t *);
esp_err_t esp_timer_stop(esp_timer_handle_t);
esp_err_t esp_timer_start_once(esp_timer_handle_t, uint64_t);
int64_t esp_timer_get_time(void);
""",
    "freertos/FreeRTOS.h": """
#include <stddef.h>
typedef unsigned TickType_t;
typedef unsigned portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
void ui_enter_critical(portMUX_TYPE *);
void ui_exit_critical(portMUX_TYPE *);
#define taskENTER_CRITICAL(lock) ui_enter_critical(lock)
#define taskEXIT_CRITICAL(lock) ui_exit_critical(lock)
#define portENTER_CRITICAL(lock) ui_enter_critical(lock)
#define portEXIT_CRITICAL(lock) ui_exit_critical(lock)
size_t strlcpy(char *, const char *, size_t);
""",
    "freertos/semphr.h": "typedef void *SemaphoreHandle_t;",
    "freertos/task.h": '#include "freertos/FreeRTOS.h"',
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lvgl-dir", type=nonblank_path, required=True, help="Read-only LVGL 9 source directory")
    parser.add_argument("--cjson-dir", type=nonblank_path, help="Read-only cJSON source directory; defaults to the sibling managed component")
    parser.add_argument("--snapshot", type=nonblank_path, help="Optional synthetic Tab5 framebuffer in PPM format")
    parser.add_argument("--watch-snapshot", type=nonblank_path, help="Optional synthetic watch framebuffer in PPM format")
    parser.add_argument("--without-heading-font", action="store_true", help="Exercise the supported 14px heading fallback")
    args = parser.parse_args()
    lvgl = args.lvgl_dir.resolve()
    cjson = (args.cjson_dir or lvgl.parent / "espressif__cjson/cJSON").resolve()
    if not (cjson / "cJSON.c").is_file():
        parser.error("--cjson-dir must contain cJSON sources")
    if not (lvgl / "src/lvgl.h").exists() and not (lvgl / "lvgl.h").exists():
        parser.error("--lvgl-dir must contain LVGL sources")
    tests = Path(__file__).resolve().parent
    component = tests.parent
    bitmap = (component / "assets/openclaw_lobster.argb8888").read_bytes()
    if len(bitmap) != 180 * 180 * 4:
        parser.error("compiled mascot must contain exactly 180 x 180 ARGB8888 pixels")
    with tempfile.TemporaryDirectory(prefix="room-ui-host-") as directory:
        root = Path(directory)
        for name, contents in SDK_HEADERS.items():
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("#pragma once\n" + contents + "\n")
        # The firmware linker embeds these same bytes; the host linker has no IDF helper.
        pixels = root / "pixels.c"
        pixels.write_text(
            'const unsigned char pixels[] __asm__("_binary_openclaw_lobster_argb8888_start") = {\n'
            + ",".join(str(value) for value in bitmap) + "\n};\n"
        )
        handwriting = (component / "assets/handwriting_english36.bin").read_bytes()
        model_metrics = json.loads((component / "assets/handwriting_english36/metrics.json").read_text())
        if len(handwriting) != 106288 or hashlib.sha256(handwriting).hexdigest() != model_metrics["model_sha256"]:
            parser.error("handwriting model does not match its recorded size/hash")
        handwriting_model = root / "handwriting_model.c"
        handwriting_model.write_text(
            'const unsigned char handwriting_model[] __asm__("_binary_handwriting_english36_bin_start") = {\n'
            + ",".join(str(value) for value in handwriting) + "\n};\n"
        )
        subprocess.run([
            sys.executable, str(component.parents[1] / "scripts/generate_watch_lobster.py"),
            "--output-dir", str(root),
        ], check=True)
        watch_pixels = root / "watch_pixels.c"
        watch_pixels.write_text(
            'const unsigned char watch_pixels[] __asm__("_binary_watch_lobster_argb8888_start") = {\n'
            + ",".join(str(value) for value in (root / "watch_lobster.argb8888").read_bytes())
            + "\n};\n"
        )
        avatars = component.parent / "esp-openclaw-directory"
        subprocess.run([
            sys.executable, str(component.parents[1] / "scripts/generate_agent_avatars.py"),
            "--output-dir", str(root),
        ], check=True)
        avatar_pixels = root / "avatar_pixels.c"
        avatar_pixels.write_text(
            'const unsigned char avatar_pixels[] __asm__("_binary_agent_avatars_argb8888_start") = {\n'
            + ",".join(str(value) for value in (root / "agent_avatars.argb8888").read_bytes())
            + "\n};\n"
        )
        binary = root / "room-ui-test"
        # Keep the actual Canvas activation/screen switch. Other Canvas APIs
        # remain the existing fixture boundaries for unrelated UI scenarios.
        canvas_object = root / "canvas.o"
        canvas_command = ["cc", "-std=gnu11", "-O1", "-g", "-fsanitize=address,undefined",
                          "-fno-sanitize-recover=all", "-ffunction-sections", "-fdata-sections",
                          "-DLV_CONF_SKIP", "-DLV_USE_OS=LV_OS_NONE"]
        for path in (root, component, component / "include", lvgl, cjson,
                     component.parent / "esp-openclaw-node/include",
                     component.parent / "esp-openclaw-ui/include",
                     component.parent / "esp-openclaw-node-provisioning/include",
                     component.parent / "esp-openclaw-talk/include",
                     component.parent / "esp-openclaw-chat/include",
                     component.parent / "esp-openclaw-directory/include"):
            canvas_command += ["-I", str(path)]
        for name in ("set_action_handler", "is_active", "get_diagnostics", "hide", "view_toggle"):
            canvas_command.append(f"-Droom_canvas_{name}=unused_canvas_{name}")
        subprocess.run([*canvas_command, "-c", str(component / "room_canvas_a2ui_store.c"),
                        "-o", str(canvas_object)], check=True)
        command = [
            "cc", "-std=gnu11", "-O1", "-g", "-fsanitize=address,undefined",
            "-fno-sanitize-recover=all", "-fno-omit-frame-pointer",
            "-DLV_CONF_SKIP", "-DLV_USE_OS=LV_OS_NONE",
            "-DLV_USE_STDLIB_MALLOC=LV_STDLIB_CLIB", "-DLV_USE_LOG=0",
            "-DLV_USE_QRCODE=1", "-DROOM_TAB5_HOST_TEST",
            "-DLV_FONT_MONTSERRAT_20=1", "-DLV_FONT_MONTSERRAT_36=1", f"-DLV_FONT_MONTSERRAT_28={0 if args.without_heading_font else 1}",
            "-I", str(root), "-I", str(component), "-I", str(component / "include"),
            "-I", str(lvgl), str(tests / "test_room_ui_controller.c"),
            "-I", str(cjson), str(cjson / "cJSON.c"),
            "-I", str(component.parent / "esp-openclaw-directory/include"),
            "-I", str(component.parent / "esp-openclaw-talk/include"),
            "-I", str(component.parent / "esp-openclaw-node-provisioning/include"),
            "-I", str(component.parent / "esp-openclaw-node/include"),
            "-I", str(component.parent / "esp-openclaw-ui/include"),
            "-I", str(component.parent / "esp-openclaw-talk/include"),
            "-I", str(component.parent / "esp-openclaw-chat/include"),
            str(component / "room_ui_controller.c"),
            str(component / "room_tab5_ui.c"),
            str(component / "room_tab5_fonts.c"),
            str(component / "room_font_latin_ext_28.c"),
            str(component / "room_font_latin_ext_36.c"),
            str(component / "room_live_talk.c"), str(component / "room_board.c"),
            str(component / "room_watch_home.c"),
            str(component / "room_watch_status.c"),
            str(component.parent / "esp-openclaw-ui/openclaw_status_bar.c"),
            str(component.parent / "esp-openclaw-ui/openclaw_connection_details.c"),
            str(component.parent / "esp-openclaw-ui/openclaw_reading.c"),
            str(component.parent / "esp-openclaw-ui/openclaw_density.c"),
            str(component.parent / "esp-openclaw-ui/openclaw_setup.c"),
            "-I", str(component.parent / "esp-openclaw-ui/tests/host"),
            str(component.parent / "esp-openclaw-ui/openclaw_preferences.c"),
            str(component.parent / "esp-openclaw-ui/tests/host/nvs.c"),
            str(component / "room_watch_navigation.c"), str(component / "room_watch_settings.c"),
            str(component / "room_watch_agents.c"),
            str(component / "room_watch_devices.c"),
            str(avatars / "esp_openclaw_avatar.c"), str(avatar_pixels),
            str(component / "room_watch_conversations.c"),
            str(component / "room_text_composer.c"),
            str(component / "room_handwriting.c"), str(component / "room_handwriting_pad.c"),
            str(handwriting_model),
            str(component / "room_face.c"),
            str(pixels), str(watch_pixels), str(component / "room_lobster.c"),
            *map(str, sorted((lvgl / "src").rglob("*.c"))),
            str(canvas_object), "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections",
            "-lm", "-o", str(binary),
        ]
        print("Building real room UI + LVGL host renderer", flush=True)
        subprocess.run(command, check=True)
        for scenario in ("tab5", "default-off", "animated", "watch"):
            arguments = [str(binary), scenario]
            if args.snapshot and scenario == "tab5":
                arguments.append(str(args.snapshot.resolve()))
            if args.watch_snapshot and scenario == "watch":
                arguments.append(str(args.watch_snapshot.resolve()))
            subprocess.run(arguments, check=True)


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        sys.exit(error.returncode if error.returncode > 0 else 1)
