"""Check the Tab5 camera component and the stock CSI mapper built for firmware."""

import hashlib
import json
from pathlib import Path
import re
import shlex


COMPONENT = "espressif/esp_video"
VERSION = "2.6.0"
SOURCE_PATH = "src/device/esp_video_csi_format.c"
SOURCE_SHA256 = "9f7cb1453031448b7f11094a6c5093d92fa3866754b42b543a0bca5e9cc946eb"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def managed_component_path(project, component):
    project = Path(project).resolve(strict=True)
    component = Path(component).absolute()
    expected = project / "managed_components/espressif__esp_video"
    if (project.name != "m5stack-tab5-room-node" or project.parent.name != "examples"
            or component != expected or component.resolve(strict=True) != expected):
        raise ValueError("Select the configured Tab5 project and its managed esp_video")
    if any(path.is_symlink() for path in component.rglob("*")):
        raise ValueError("Managed component must not contain symbolic links")
    return project, component


def compiled_mapper(build, component):
    source = component / SOURCE_PATH
    if digest(source.read_bytes()) != SOURCE_SHA256:
        raise ValueError("Unexpected esp_video 2.6.0 camera mapper")
    commands = json.loads((build / "compile_commands.json").read_text())
    selected = [entry for entry in commands if Path(entry["file"]).name == Path(SOURCE_PATH).name]
    if len(selected) != 1:
        raise ValueError("Build must compile exactly one camera format mapper")
    command = selected[0]
    directory = Path(command["directory"])
    if (directory / command["file"]).resolve(strict=True) != component / SOURCE_PATH:
        raise ValueError("Build selects a different camera format mapper")
    arguments = command.get("arguments")
    if arguments is None:
        arguments = shlex.split(command["command"])
    if (arguments.count("-c") != 1 or arguments.index("-c") + 1 == len(arguments)
            or (directory / arguments[arguments.index("-c") + 1]).resolve(strict=True)
            != component / SOURCE_PATH):
        raise ValueError("Camera compiler invocation selects a different source")
    if arguments.count("-o") != 1 or arguments.index("-o") + 1 == len(arguments):
        raise ValueError("Camera compile command must identify its output object")
    output = (directory / arguments[arguments.index("-o") + 1]).resolve()
    if not output.is_relative_to(build):
        raise ValueError("Camera object must be inside the selected build")
    with output.open("rb") as stream:
        header = stream.read(20)
    if (header[:6] != b"\x7fELF\x01\x01" or header[16:20] != b"\x01\x00\xf3\x00"
            or output.stat().st_mtime_ns < source.stat().st_mtime_ns):
        raise ValueError("Camera mapper needs a current ELF32 RISC-V relocatable object")
    return {
        "source": SOURCE_PATH,
        "source_sha256": SOURCE_SHA256,
        "compiled_object": {
            "path": output.relative_to(build).as_posix(),
            "sha256": digest(output.read_bytes()),
        },
    }


def validate_component_hash(component, expected):
    from idf_component_tools.errors import ProcessingError
    from idf_component_tools.hash_tools.errors import ValidatingHashError
    from idf_component_tools.hash_tools.validate import (
        validate_hash_eq_hashdir,
        validate_hash_eq_hashfile,
    )
    try:
        validate_hash_eq_hashfile(component, expected)
        validate_hash_eq_hashdir(component, expected)
    except (ProcessingError, ValidatingHashError) as error:
        raise ValueError("Camera component bytes do not match the selected profile") from error


def verify_component(project, component, build, dependencies):
    from ruamel.yaml import YAML
    from ruamel.yaml.error import YAMLError

    project, component = managed_component_path(project, component)
    build = Path(build).resolve(strict=True)
    if not build.is_relative_to(project):
        raise ValueError("Camera build must be inside the selected project")
    if (not isinstance(dependencies, dict)
            or not isinstance(dependencies.get("dependencies"), dict)):
        raise ValueError("Dependency lock must contain a dependency mapping")
    dependency = dependencies["dependencies"].get(COMPONENT)
    if not isinstance(dependency, dict) or not isinstance(dependency.get("source"), dict):
        raise ValueError("Resolved camera component must have a registry source")
    source = dependency["source"]
    version, expected = dependency.get("version"), dependency.get("component_hash")
    if (dependencies.get("target") != "esp32p4"
            or not isinstance(version, str) or not version
            or not isinstance(expected, str) or re.fullmatch(r"[0-9a-f]{64}", expected) is None
            or source.get("type") != "service"
            or not isinstance(source.get("registry_url"), str) or not source["registry_url"]):
        raise ValueError("Resolved camera component has an invalid lock identity")
    validate_component_hash(component, expected)
    try:
        manifest = YAML(typ="safe").load((component / "idf_component.yml").read_text())
    except YAMLError as error:
        raise ValueError("Camera component manifest is invalid") from error
    if not isinstance(manifest, dict) or manifest.get("version") != version:
        raise ValueError("Camera component manifest version differs from the lock")

    # Other unmodified registry versions can use a different source layout.
    if version == VERSION:
        return compiled_mapper(build, component)
    return None
