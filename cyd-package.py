#!/usr/bin/env python3
"""Build and package a CYD application for SD-card deployment."""

import argparse
import fnmatch
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

try:
    from PIL import Image, UnidentifiedImageError
except ImportError:
    print("ERROR: Pillow is required. Install it with: python -m pip install Pillow", file=sys.stderr)
    raise SystemExit(1)


METADATA_KEYS = ("CYD_APP_NAME", "CYD_APP_VERSION", "CYD_APP_ICON", "CYD_APP_ID")
SUPPORTED_ICON_FORMATS = {".jpg", ".jpeg", ".png", ".bmp", ".webp"}
APPLICATION_ID_PATTERN = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]*$")


class PackageError(Exception):
    """An expected packaging failure with a user-facing message."""


def resolve_source(argument, project_dir):
    requested = Path(argument)
    if requested.suffix and requested.suffix.lower() != ".cpp":
        raise PackageError("The application argument must be a name or a .cpp filename.")

    if requested.suffix.lower() == ".cpp":
        filename = requested.name
        candidates = [requested if requested.is_absolute() else project_dir / requested]
        if requested.parent == Path("."):
            candidates.append(project_dir / "src" / filename)
    else:
        filename = requested.name + ".cpp"
        candidates = [requested if requested.is_absolute() else project_dir / requested]
        candidates = [Path(str(path) + ".cpp") for path in candidates]
        if requested.parent == Path("."):
            candidates.append(project_dir / "src" / filename)

    found = []
    for candidate in candidates:
        candidate = candidate.resolve()
        if candidate.is_file() and candidate not in found:
            found.append(candidate)

    if not found:
        raise PackageError(
            "Could not find the application source. Checked "
            + ", ".join(str(path) for path in candidates)
        )
    if len(found) > 1:
        raise PackageError(
            "The application source is ambiguous. Specify its path: "
            + ", ".join(str(path) for path in found)
        )
    return found[0]


def read_metadata(source_path):
    source = source_path.read_text(encoding="utf-8")
    metadata = {}

    for key in METADATA_KEYS:
        pattern = re.compile(
            r"^\s*#\s*define\s+" + re.escape(key) +
            r"\s+(\"(?:\\.|[^\"\\])*\")\s*$",
            re.MULTILINE,
        )
        matches = pattern.findall(source)
        if len(matches) != 1:
            detail = "missing" if not matches else "defined more than once"
            raise PackageError(f"Required metadata definition {key} is {detail}.")
        try:
            value = json.loads(matches[0])
        except json.JSONDecodeError as error:
            raise PackageError(f"Metadata definition {key} has an invalid quoted string: {error}")
        if not isinstance(value, str) or not value.strip():
            raise PackageError(f"Metadata definition {key} must not be empty.")
        metadata[key] = value

    if not APPLICATION_ID_PATTERN.fullmatch(metadata["CYD_APP_ID"]):
        raise PackageError(
            "CYD_APP_ID must contain only letters, numbers, underscores, and hyphens, "
            "and must start with a letter or number."
        )
    return metadata


def resolve_icon(icon_value, project_dir):
    relative_path = Path(icon_value)
    if relative_path.is_absolute():
        raise PackageError("CYD_APP_ICON must be a path relative to the project directory.")
    icon_path = (project_dir / relative_path).resolve()
    try:
        icon_path.relative_to(project_dir)
    except ValueError:
        raise PackageError("CYD_APP_ICON must stay inside the project directory.")

    if icon_path.suffix.lower() not in SUPPORTED_ICON_FORMATS:
        raise PackageError(
            "Unsupported icon format. Use JPG, JPEG, PNG, BMP, or WebP."
        )
    if not icon_path.is_file():
        raise PackageError(f"Icon file does not exist: {icon_path}")
    try:
        with Image.open(icon_path) as image:
            image.verify()
    except (UnidentifiedImageError, OSError, ValueError) as error:
        raise PackageError(f"Could not read icon {icon_path}: {error}")
    return icon_path


def find_platformio():
    executable = shutil.which("pio")
    if executable:
        return executable

    platformio_env = Path.home() / ".platformio" / "penv"
    if os.name == "nt":
        candidates = [
            platformio_env / "Scripts" / "pio.exe",
            platformio_env / "Scripts" / "platformio.exe",
        ]
    else:
        candidates = [platformio_env / "bin" / "pio"]

    for candidate in candidates:
        if candidate.is_file():
            return str(candidate)
    raise PackageError("PlatformIO CLI was not found. Install PlatformIO Core and ensure `pio` is available.")


def load_platformio_config(pio, project_dir):
    try:
        result = subprocess.run(
            [pio, "project", "config", "--json-output"],
            cwd=project_dir,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )
    except OSError as error:
        raise PackageError(f"Could not read PlatformIO configuration: {error}")

    if result.returncode != 0:
        raise PackageError(
            "Could not read PlatformIO configuration:\n" + result.stdout.strip()
        )
    try:
        sections = json.loads(result.stdout)
    except json.JSONDecodeError as error:
        raise PackageError(f"PlatformIO returned invalid configuration data: {error}")

    global_options = {}
    environments = []
    for section_name, options in sections:
        settings = dict(options)
        if section_name == "platformio":
            global_options.update(settings)
        elif section_name.startswith("env:"):
            environments.append((section_name.split(":", 1)[1], settings))

    if not environments:
        raise PackageError("No PlatformIO environments were found in platformio.ini.")
    return global_options, environments


def source_is_selected(source_path, project_dir, source_dir, settings, global_options):
    filters = settings.get("build_src_filter", settings.get("src_filter"))
    if filters is None:
        return True
    if isinstance(filters, str):
        filters = [filters]

    src_root = Path(global_options.get("src_dir", source_dir))
    if not src_root.is_absolute():
        src_root = project_dir / src_root
    try:
        relative_source = source_path.relative_to(src_root.resolve()).as_posix()
    except ValueError:
        relative_source = source_path.name

    rules = []
    for item in filters:
        match = re.fullmatch(r"\s*([+-])<(.+)>\s*", str(item))
        if match:
            rules.append((match.group(1), match.group(2).replace("\\", "/")))
    if not rules:
        return True

    included = not any(action == "+" for action, _ in rules)
    for action, pattern in rules:
        matches_source = (
            fnmatch.fnmatchcase(relative_source, pattern)
            or fnmatch.fnmatchcase(Path(relative_source).name, pattern)
        )
        if matches_source:
            included = action == "+"
    return included


def run_build(pio, project_dir, environment):
    print(f"Compiling {environment} with PlatformIO...")
    try:
        process = subprocess.Popen(
            [pio, "run", "-e", environment],
            cwd=project_dir,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
        )
    except OSError as error:
        raise PackageError(f"Could not start PlatformIO: {error}")

    output = []
    if process.stdout is not None:
        for line in process.stdout:
            print(line, end="", flush=True)
            output.append(line)
        process.stdout.close()
    return_code = process.wait()
    if return_code != 0:
        raise PackageError(f"PlatformIO build failed with exit code {return_code}.")
    print("BUILD SUCCESSFUL\n")
    return "".join(output)


def firmware_for_environment(environment, settings, global_options, build_output, project_dir):
    normalized_output = build_output.replace("\\", "/")
    output_pattern = re.compile(
        r"(?P<path>(?:[A-Za-z]:)?[^ \t\r\n\"']*?\.pio/build/"
        + re.escape(environment)
        + r"/firmware\.bin)",
        re.IGNORECASE,
    )
    for line in normalized_output.splitlines():
        match = output_pattern.search(line)
        if match:
            path = Path(match.group("path"))
            if not path.is_absolute():
                path = project_dir / path
            if path.is_file():
                return path.resolve()

    build_dir = settings.get("build_dir", global_options.get("build_dir", ".pio/build"))
    if isinstance(build_dir, list):
        build_dir = build_dir[0] if build_dir else ".pio/build"
    build_dir = Path(str(build_dir)).expanduser()
    if not build_dir.is_absolute():
        build_dir = project_dir / build_dir
    return (build_dir / environment / "firmware.bin").resolve()


def select_environment(source_path, project_dir, global_options, environments):
    source_dir = global_options.get("src_dir", "src")
    matching = [
        (name, settings)
        for name, settings in environments
        if source_is_selected(
            source_path, project_dir, source_dir, settings, global_options
        )
    ]
    if not matching:
        raise PackageError(
            f"No PlatformIO environment includes {source_path.name} in its source filter."
        )
    if len(matching) > 1:
        names = ", ".join(name for name, _ in matching)
        raise PackageError(
            f"Multiple PlatformIO environments include {source_path.name} ({names}); "
            "refusing to build more than one environment."
        )
    return matching[0]


def select_firmware(environment, settings, global_options, build_output, project_dir):
    firmware = firmware_for_environment(
        environment, settings, global_options, build_output, project_dir
    )
    if not firmware.is_file() or firmware.stat().st_size == 0:
        raise PackageError(
            f"No non-empty firmware binary was found for environment: {environment}."
        )
    return firmware


def convert_icon(source_path, destination_path):
    with Image.open(source_path) as source:
        image = source.convert("RGBA")
    image.thumbnail((64, 64), Image.Resampling.LANCZOS)

    canvas = Image.new("RGBA", (64, 64), (0, 0, 0, 255))
    canvas.alpha_composite(image, ((64 - image.width) // 2, (64 - image.height) // 2))
    canvas.convert("RGB").save(destination_path, format="BMP")


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as firmware:
        for chunk in iter(lambda: firmware.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def verify_package(manifest_path, firmware_path, icon_path, image_size, checksum):
    if not firmware_path.is_file() or firmware_path.stat().st_size == 0:
        raise PackageError(f"Firmware binary is missing or empty: {firmware_path}")

    try:
        with Image.open(icon_path) as icon:
            icon.load()
            if icon.format != "BMP" or icon.size != (64, 64) or icon.mode != "RGB":
                raise PackageError("Converted icon must be a readable 64x64 RGB BMP.")
    except (UnidentifiedImageError, OSError, ValueError) as error:
        raise PackageError(f"Converted icon is not readable: {error}")

    header = icon_path.read_bytes()[:54]
    if (
        len(header) < 54
        or struct.unpack_from("<H", header, 28)[0] != 24
        or struct.unpack_from("<I", header, 30)[0] != 0
    ):
        raise PackageError("Converted icon is not an uncompressed 24-bit BMP.")

    actual_size = firmware_path.stat().st_size
    actual_checksum = sha256_file(firmware_path)
    if actual_size != image_size:
        raise PackageError("Manifest firmware size does not match the BIN file.")
    if actual_checksum != checksum:
        raise PackageError("Manifest SHA256 does not match the BIN file.")

    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise PackageError(f"Could not read generated JSON manifest: {error}")
    if manifest.get("image_size") != actual_size:
        raise PackageError("Generated JSON has an incorrect image_size.")
    if manifest.get("sha256") != actual_checksum:
        raise PackageError("Generated JSON has an incorrect SHA256.")


def display_path(path):
    try:
        return "~/" + path.relative_to(Path.home()).as_posix()
    except ValueError:
        return str(path)


def main():
    parser = argparse.ArgumentParser(description="Build and package a CYD application.")
    parser.add_argument("application", help="application name or .cpp filename")
    args = parser.parse_args()

    try:
        project_dir = Path.cwd().resolve()
        if not (project_dir / "platformio.ini").is_file():
            raise PackageError("Run this utility from the PlatformIO project directory.")

        source_path = resolve_source(args.application, project_dir)
        metadata = read_metadata(source_path)
        icon_source = resolve_icon(metadata["CYD_APP_ICON"], project_dir)
        pio = find_platformio()
        global_options, environments = load_platformio_config(pio, project_dir)

        print("CYD PACKAGE UTILITY")
        print("-------------------\n")
        print(f"Application: {metadata['CYD_APP_NAME']}")
        print(f"Version:     {metadata['CYD_APP_VERSION']}")
        print(f"ID:          {metadata['CYD_APP_ID']}\n")

        environment, environment_settings = select_environment(
            source_path, project_dir, global_options, environments
        )
        build_output = run_build(pio, project_dir, environment)
        firmware_source = select_firmware(
            environment,
            environment_settings,
            global_options,
            build_output,
            project_dir,
        )

        deploy_dir = Path.home() / "Desktop" / "DEPLOY"
        images_dir = deploy_dir / "images"
        deploy_dir.mkdir(parents=True, exist_ok=True)
        images_dir.mkdir(parents=True, exist_ok=True)

        app_id = metadata["CYD_APP_ID"]
        firmware_destination = images_dir / f"{app_id}.bin"
        icon_destination = images_dir / f"{app_id}.bmp"
        manifest_destination = deploy_dir / f"{app_id}.json"

        print("Processing icon...")
        convert_icon(icon_source, icon_destination)
        print("64x64 BMP created.\n")

        print("Creating package...")
        shutil.copyfile(firmware_source, firmware_destination)
        image_size = firmware_destination.stat().st_size
        checksum = sha256_file(firmware_destination)
        manifest = {
            "format": 1,
            "id": app_id,
            "name": metadata["CYD_APP_NAME"],
            "version": metadata["CYD_APP_VERSION"],
            "imagefile": f"images/{app_id}.bin",
            "icon": f"images/{app_id}.bmp",
            "board": "ESP32-2432S028R",
            "image_size": image_size,
            "sha256": checksum,
        }
        manifest_destination.write_text(
            json.dumps(manifest, indent=4, ensure_ascii=False) + "\n",
            encoding="utf-8",
        )

        verify_package(
            manifest_destination,
            firmware_destination,
            icon_destination,
            image_size,
            checksum,
        )

        print(f"\nFirmware:  {image_size:,} bytes")
        print(f"SHA256:    {checksum}")
        print("\nPackage created:")
        print(display_path(manifest_destination))
        print(display_path(firmware_destination))
        print(display_path(icon_destination))
        print("\nPACKAGE SUCCESSFUL")
        return 0
    except PackageError as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1
    except OSError as error:
        print(f"ERROR: File operation failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
