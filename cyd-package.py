#!/usr/bin/env python3
"""Build and package a CYD application for SD-card deployment."""

import argparse
import base64
from datetime import datetime, timezone
import fnmatch
import hashlib
import io
import json
import mimetypes
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import urllib.error
import urllib.parse
import urllib.request
import uuid

try:
    from PIL import Image, UnidentifiedImageError
except ImportError:
    print("ERROR: Pillow is required. Install it with: python -m pip install Pillow", file=sys.stderr)
    raise SystemExit(1)


METADATA_KEYS = ("CYD_APP_NAME", "CYD_APP_VERSION", "CYD_APP_ICON", "CYD_APP_ID")
OPTIONAL_METADATA_KEYS = ("CYD_APP_ASSETPATH", "CYD_APP_INSTALL_TO")
SUPPORTED_ICON_FORMATS = {".jpg", ".jpeg", ".png", ".bmp", ".webp"}
APPLICATION_ID_PATTERN = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]*$")
SEMANTIC_VERSION_PATTERN = re.compile(r"^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$")
WEBSITE_BASE_URL = "https://kangry.com/cyd-apps"
HTTP_TIMEOUT_SECONDS = 30
UPLOAD_TIMEOUT_SECONDS = 300
# Limits of the website (index.php), counting the firmware and icon as artifacts.
MAX_ARTIFACTS = 100
MAX_ARTIFACT_BYTES = 32 * 1024 * 1024
# Limit of websites with an index.php that cannot tell which files it has.
OLD_WEBSITE_MAX_ARTIFACTS = 32
# Size of the "selector" partition in partitions_menu.csv.
MENU_PARTITION_BYTES = 0x60000
# Largest answer that is safe for App Update 1.0.0 to 1.0.2.
OLD_UPDATER_MAX_BYTES = 4096
MAX_ASSET_PATH_LENGTH = 128
ASSET_PATH_SEGMENT_PATTERN = re.compile(r"^[A-Za-z0-9_-][A-Za-z0-9 ._-]*$")
IGNORED_ASSET_NAMES = {"thumbs.db", "desktop.ini"}
SCRIPT_DIRECTORY = Path(__file__).resolve().parent
RELEASE_SIGNATURE_DOMAIN = b"CYD-RELEASE-V1\x00"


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

    for key in METADATA_KEYS + OPTIONAL_METADATA_KEYS:
        pattern = re.compile(
            r"^\s*#\s*define\s+" + re.escape(key) +
            r"\s+(\"(?:\\.|[^\"\\])*\")\s*$",
            re.MULTILINE,
        )
        matches = pattern.findall(source)
        if key in OPTIONAL_METADATA_KEYS and not re.search(
            r"^\s*#\s*define\s+" + re.escape(key) + r"\b", source, re.MULTILINE
        ):
            continue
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
    if "CYD_APP_INSTALL_TO" in metadata:
        if metadata["CYD_APP_INSTALL_TO"] != "menu":
            raise PackageError('CYD_APP_INSTALL_TO can only be "menu".')
        if "CYD_APP_ASSETPATH" in metadata:
            raise PackageError("The menu cannot have a CYD_APP_ASSETPATH.")
    return metadata


def parse_semantic_version(version):
    match = SEMANTIC_VERSION_PATTERN.fullmatch(version)
    if not match:
        raise PackageError(
            f"Invalid semantic version {version!r}; expected MAJOR.MINOR.PATCH."
        )
    return tuple(int(component) for component in match.groups())


def select_upload_version(source_version, published_versions):
    source_tuple = parse_semantic_version(source_version)
    published_tuples = [
        parse_semantic_version(version) for version in published_versions
    ]
    if not published_tuples:
        return source_version

    latest = max(published_tuples)
    if source_tuple in published_tuples or source_tuple <= latest:
        return f"{latest[0]}.{latest[1]}.{latest[2] + 1}"
    return source_version


def update_source_version(source_path, current_version, selected_version):
    if current_version == selected_version:
        return

    version_definition = re.compile(
        r'^([ \t]*#[ \t]*define[ \t]+CYD_APP_VERSION[ \t]+)'
        r'("(?:\\.|[^"\\])*")([ \t]*(?:\r?\n|$))',
        re.MULTILINE,
    )
    try:
        original_bytes = source_path.read_bytes()
        original = original_bytes.decode("utf-8")
    except (OSError, UnicodeDecodeError) as error:
        raise PackageError(f"Could not read application source version: {error}")

    matches = list(version_definition.finditer(original))
    if len(matches) != 1:
        raise PackageError(
            "Could not safely update the source version: expected exactly one "
            "CYD_APP_VERSION definition."
        )

    match = matches[0]
    try:
        found_version = json.loads(match.group(2))
    except json.JSONDecodeError as error:
        raise PackageError(f"Source version definition is invalid: {error}")
    if found_version != current_version:
        raise PackageError(
            "Could not safely update the source version: it changed while packaging."
        )

    replacement = (
        match.group(1) + json.dumps(selected_version) + match.group(3)
    )
    updated = original[:match.start()] + replacement + original[match.end():]
    try:
        source_path.write_bytes(updated.encode("utf-8"))
        saved = source_path.read_bytes().decode("utf-8")
    except (OSError, UnicodeDecodeError) as error:
        raise PackageError(f"Could not save updated source version: {error}")

    if saved != updated:
        raise PackageError("Updated source version did not persist correctly.")
    saved_match = version_definition.search(saved)
    if (
        saved_match is None
        or json.loads(saved_match.group(2)) != selected_version
        or saved != original[:match.start()] + replacement + original[match.end():]
    ):
        raise PackageError("Could not verify the updated source version.")


def decode_json_response(body, description):
    try:
        return json.loads(body.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise PackageError(f"{description} returned invalid JSON: {error}")


def response_message(payload):
    if not isinstance(payload, dict):
        return None
    for key in ("message", "error", "detail"):
        value = payload.get(key)
        if isinstance(value, str) and value.strip():
            return value.strip()
        if isinstance(value, dict):
            nested_message = value.get("message")
            if isinstance(nested_message, str) and nested_message.strip():
                return nested_message.strip()
    return None


def is_application_not_found_response(payload, app_id):
    if not isinstance(payload, dict):
        return False

    error_value = payload.get("error")
    code = payload.get("code")
    if isinstance(error_value, dict):
        code = error_value.get("code", code)
    if isinstance(code, str) and code.lower() in {
        "app_not_found",
        "application_not_found",
    }:
        return True

    message = response_message(payload)
    if message is None:
        return False
    normalized = message.lower()
    if any(
        phrase in normalized
        for phrase in (
            "application not found",
            "app not found",
            "application does not exist",
            "unknown application",
        )
    ):
        return True

    identifier = app_id.lower()
    return any(
        phrase in normalized
        for phrase in (
            f"application {identifier} not found",
            f"app {identifier} not found",
            f"application {identifier} does not exist",
        )
    )


def extract_published_versions(payload, app_id):
    if not isinstance(payload, dict):
        raise PackageError("Application lookup returned an unexpected JSON response.")
    if payload.get("success") is False:
        message = response_message(payload) or "The website rejected the lookup."
        raise PackageError(f"Application lookup failed: {message}")

    response_app = payload.get("app")
    if isinstance(response_app, dict):
        returned_key = response_app.get("app_key")
    else:
        returned_key = None
    if returned_key is None:
        returned_key = payload.get("app_key", payload.get("app_id"))
    if returned_key is not None and returned_key != app_id:
        raise PackageError("Application lookup returned a different application.")

    if returned_key is None:
        returned_id = (
            response_app.get("id")
            if isinstance(response_app, dict)
            else payload.get("id")
        )
        if isinstance(returned_id, str) and returned_id != app_id:
            raise PackageError("Application lookup returned a different application.")

    releases = payload.get("releases")
    if releases is None and isinstance(response_app, dict):
        releases = response_app.get("releases")
    if releases is None and isinstance(payload.get("data"), dict):
        releases = payload["data"].get("releases")
    if not isinstance(releases, list):
        raise PackageError(
            "Application lookup response did not contain a releases list."
        )

    versions = []
    for index, release in enumerate(releases):
        if isinstance(release, str):
            version = release
        elif isinstance(release, dict):
            version = release.get("version")
        else:
            version = None
        if not isinstance(version, str):
            raise PackageError(
                f"Application lookup returned an invalid release at index {index}."
            )
        parse_semantic_version(version)
        versions.append(version)
    return versions


def fetch_published_versions(app_id):
    encoded_app_id = urllib.parse.quote(app_id, safe="")
    url = f"{WEBSITE_BASE_URL}/index.php?action=app&id={encoded_app_id}"
    request = urllib.request.Request(url, headers={"Accept": "application/json"})
    try:
        with urllib.request.urlopen(request, timeout=HTTP_TIMEOUT_SECONDS) as response:
            body = response.read()
    except urllib.error.HTTPError as error:
        body = error.read()
        if error.code == 404:
            payload = decode_json_response(body, "Application lookup")
            if is_application_not_found_response(payload, app_id):
                return []
            message = response_message(payload) or "Unexpected 404 response."
            raise PackageError(f"Application lookup failed (HTTP 404): {message}")
        payload = decode_json_response(body, "Application lookup")
        message = response_message(payload) or error.reason
        raise PackageError(
            f"Application lookup failed (HTTP {error.code}): {message}"
        )
    except urllib.error.URLError as error:
        raise PackageError(f"Website unavailable during application lookup: {error}")
    except OSError as error:
        raise PackageError(f"Website unavailable during application lookup: {error}")

    payload = decode_json_response(body, "Application lookup")
    return extract_published_versions(payload, app_id)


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


def collect_assets(asset_path, deploy_dir):
    """Return {artifact key: (file, path on the SD card)} for an asset folder."""
    segments = asset_path.strip("/").split("/")
    # The SD card root is refused: it holds other apps and the Wi-Fi logins.
    if not all(ASSET_PATH_SEGMENT_PATTERN.fullmatch(part) for part in segments):
        raise PackageError(
            "CYD_APP_ASSETPATH must name a folder on the SD card, such as \"/AR\"."
        )
    if segments[0].lower() == "images":
        raise PackageError("CYD_APP_ASSETPATH must not use the shared images folder.")

    deploy_dir = deploy_dir.resolve()
    asset_dir = deploy_dir.joinpath(*segments)
    if not asset_dir.is_dir():
        raise PackageError(f"Asset folder does not exist: {asset_dir}")

    assets = {}
    for path in sorted(asset_dir.rglob("*")):
        if (
            not path.is_file()
            or path.name.startswith(".")
            or path.name.lower() in IGNORED_ASSET_NAMES
            or path.suffix.lower() == ".part"
        ):
            continue
        relative_path = path.relative_to(deploy_dir)
        sd_path = relative_path.as_posix()
        try:
            path.resolve().relative_to(asset_dir.resolve())
        except ValueError:
            raise PackageError(f"Asset is a link to another folder: {sd_path}")
        if (
            len(sd_path) > MAX_ASSET_PATH_LENGTH
            or not all(
                ASSET_PATH_SEGMENT_PATTERN.fullmatch(part)
                for part in relative_path.parts
            )
        ):
            raise PackageError(
                f"Asset name is too long or has unsupported characters: {sd_path}"
            )
        size = path.stat().st_size
        if size == 0 or size > MAX_ARTIFACT_BYTES:
            raise PackageError(
                f"Asset must be between 1 byte and "
                f"{MAX_ARTIFACT_BYTES // (1024 * 1024)} MB: {sd_path}"
            )
        # Keys may only contain letters, numbers, underscores, and hyphens.
        key = "asset_" + re.sub(r"[^A-Za-z0-9_-]", "_", sd_path)
        if len(key) > 64 or key in assets:
            key = "asset_" + hashlib.sha256(sd_path.encode("utf-8")).hexdigest()[:32]
        assets[key] = (path, sd_path)

    if not assets:
        raise PackageError(f"Asset folder contains no files: {asset_dir}")
    if len(assets) + 2 > MAX_ARTIFACTS:
        raise PackageError(
            f"Too many assets: {len(assets)}. The website accepts "
            f"{MAX_ARTIFACTS - 2} besides the firmware and icon."
        )
    return assets


def report_assets(asset_path, assets):
    total = sum(path.stat().st_size for path, _ in assets.values())
    print(f"Assets:      {len(assets)} files, {total:,} bytes from {asset_path}")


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


def convert_icon(source_path, destination):
    with Image.open(source_path) as source:
        image = source.convert("RGBA")
    image.thumbnail((64, 64), Image.Resampling.LANCZOS)

    canvas = Image.new("RGBA", (64, 64), (0, 0, 0, 255))
    canvas.alpha_composite(image, ((64 - image.width) // 2, (64 - image.height) // 2))
    canvas.convert("RGB").save(destination, format="BMP")


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as firmware:
        for chunk in iter(lambda: firmware.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run_signer(signed_file, description="firmware"):
    signer = SCRIPT_DIRECTORY / "cyd-sign.py"
    if not signer.is_file():
        raise PackageError(f"Signing script was not found: {signer}")
    try:
        result = subprocess.run(
            [sys.executable, str(signer), str(signed_file)],
            cwd=SCRIPT_DIRECTORY,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )
    except OSError as error:
        raise PackageError(f"Could not start {description} signing: {error}")
    if result.returncode != 0:
        detail = (result.stderr or result.stdout).strip()
        raise PackageError(f"{description.capitalize()} signing failed: {detail}")

    digest_match = re.search(r"^SHA256:\s*([0-9a-fA-F]{64})\s*$",
                             result.stdout, re.MULTILINE)
    signature_match = re.search(r"^Signature:\s*(\S+)\s*$",
                                result.stdout, re.MULTILINE)
    if digest_match is None or signature_match is None:
        raise PackageError(
            f"Signing script returned incomplete {description} signature data."
        )

    digest = digest_match.group(1).lower()
    signature = signature_match.group(1)
    try:
        decoded_signature = base64.b64decode(signature, validate=True)
    except (ValueError, base64.binascii.Error) as error:
        raise PackageError(f"Signing script returned invalid Base64: {error}")
    if len(decoded_signature) != 64:
        raise PackageError(
            f"Signing script returned an invalid {description} Ed25519 signature."
        )
    if digest != sha256_file(signed_file):
        raise PackageError(f"Signing script returned an incorrect {description} SHA256.")
    return digest, signature


def verify_file_signature(signed_file, digest, signature, description):
    verifier = SCRIPT_DIRECTORY / "cyd-verify.py"
    if not verifier.is_file():
        raise PackageError(f"Signature verification script was not found: {verifier}")
    try:
        result = subprocess.run(
            [
                sys.executable,
                str(verifier),
                str(signed_file),
                digest,
                signature,
            ],
            cwd=SCRIPT_DIRECTORY,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )
    except OSError as error:
        raise PackageError(f"Could not start signature verification: {error}")
    if result.stdout:
        print(result.stdout, end="" if result.stdout.endswith("\n") else "\n")
    if result.returncode != 0:
        raise PackageError(f"{description.capitalize()} signature verification failed.")


def create_upload_manifest(metadata, firmware_path, icon_path,
                           firmware_digest, signature, assets):
    app_id = metadata["CYD_APP_ID"]
    firmware_name = f"{app_id}.bin"
    icon_name = f"{app_id}.bmp"
    firmware_size = firmware_path.stat().st_size
    icon_size = icon_path.stat().st_size
    manifest = {
        "format": 1,
        "id": app_id,
        "name": metadata["CYD_APP_NAME"],
        "version": metadata["CYD_APP_VERSION"],
        "imagefile": f"images/{firmware_name}",
        "icon": f"images/{icon_name}",
        "board": "ESP32-2432S028R",
        "image_size": firmware_size,
        "sha256": firmware_digest,
        "release_date": datetime.now(timezone.utc).isoformat(
            timespec="seconds"
        ).replace("+00:00", "Z"),
        "artifacts": {
            "firmware": {
                "file": firmware_name,
                "size": firmware_size,
                "sha256": firmware_digest,
                "signature": signature,
            },
            "icon": {
                "file": icon_name,
                "size": icon_size,
                "sha256": sha256_file(icon_path),
            },
        },
    }
    for key, (path, sd_path) in assets.items():
        manifest["artifacts"][key] = {
            "file": path.name,
            "path": sd_path,
            "size": path.stat().st_size,
            "sha256": sha256_file(path),
        }
    if metadata.get("CYD_APP_INSTALL_TO") == "menu":
        # App Update writes the firmware to the menu partition. Without these fields,
        # App Update versions that cannot do that refuse the release, and the menu
        # does not list its own manifest as an application.
        manifest["install_to"] = "menu"
        for field in ("imagefile", "icon", "image_size", "sha256"):
            del manifest[field]
        del manifest["artifacts"]["icon"]
    return manifest


def release_signature_payload(manifest):
    unsigned_manifest = dict(manifest)
    unsigned_manifest.pop("release_signature", None)
    canonical_json = json.dumps(
        unsigned_manifest,
        ensure_ascii=False,
        separators=(",", ":"),
        sort_keys=True,
    )
    return RELEASE_SIGNATURE_DOMAIN + canonical_json.encode("utf-8")


def verify_upload_package(manifest_path, firmware_path, icon_path,
                          app_id, version, assets):
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise PackageError(f"Could not validate upload manifest: {error}")
    if manifest.get("id") != app_id or manifest.get("version") != version:
        raise PackageError("Upload manifest has an unexpected application ID or version.")

    artifacts = manifest.get("artifacts")
    if not isinstance(artifacts, dict):
        raise PackageError("Upload manifest is missing its artifacts object.")
    expected_artifacts = {
        "firmware": (firmware_path, f"{app_id}.bin"),
        "icon": (icon_path, f"{app_id}.bmp"),
    }
    if manifest.get("install_to") == "menu":
        del expected_artifacts["icon"]
    for key, (path, sd_path) in assets.items():
        expected_artifacts[key] = (path, path.name)
        if artifacts.get(key, {}).get("path") != sd_path:
            raise PackageError(f"Upload manifest has an invalid path for {key}.")
    if set(artifacts) != set(expected_artifacts):
        raise PackageError("Upload manifest has unexpected artifacts.")
    for key, (path, expected_filename) in expected_artifacts.items():
        artifact = artifacts.get(key)
        if not isinstance(artifact, dict):
            raise PackageError(f"Upload manifest is missing the {key} artifact.")
        if artifact.get("file") != expected_filename:
            raise PackageError(f"Upload manifest has an invalid {key} filename.")
        if artifact.get("size") != path.stat().st_size:
            raise PackageError(f"Upload manifest has an incorrect {key} size.")
        if artifact.get("sha256") != sha256_file(path):
            raise PackageError(f"Upload manifest has an incorrect {key} SHA256.")

    firmware_signature = artifacts["firmware"].get("signature")
    if not isinstance(firmware_signature, str):
        raise PackageError("Upload manifest is missing the firmware signature.")
    release_signature = manifest.get("release_signature")
    if not isinstance(release_signature, str):
        raise PackageError("Upload manifest is missing its release signature.")
    for label, signature in (
        ("Firmware", firmware_signature),
        ("Release", release_signature),
    ):
        try:
            decoded = base64.b64decode(signature, validate=True)
        except (ValueError, base64.binascii.Error) as error:
            raise PackageError(f"{label} signature is invalid Base64: {error}")
        if len(decoded) != 64:
            raise PackageError(f"{label} signature has an invalid Ed25519 length.")
    return firmware_signature, release_signature


def build_multipart_body(manifest_text, artifacts, boundary):
    body = bytearray()
    boundary_bytes = boundary.encode("ascii")

    def add_part(headers, content):
        body.extend(b"--" + boundary_bytes + b"\r\n")
        for header in headers:
            body.extend(header.encode("utf-8") + b"\r\n")
        body.extend(b"\r\n")
        body.extend(content)
        body.extend(b"\r\n")

    add_part(
        [
            'Content-Disposition: form-data; name="manifest"',
            "Content-Type: application/json; charset=utf-8",
        ],
        manifest_text.encode("utf-8"),
    )
    for key, path in artifacts.items():
        if key == "firmware":
            content_type = "application/octet-stream"
        else:
            content_type = (
                mimetypes.guess_type(path.name)[0] or "application/octet-stream"
            )
        add_part(
            [
                f'Content-Disposition: form-data; name="artifact_{key}"; '
                f'filename="{path.name}"',
                f"Content-Type: {content_type}",
            ],
            path.read_bytes(),
        )
    body.extend(b"--" + boundary_bytes + b"--\r\n")
    return bytes(body)


def upload_package(manifest, firmware_path, icon_path, assets, stored, limits):
    url = f"{WEBSITE_BASE_URL}/index.php?action=upload"
    boundary = "----CYDPackage" + uuid.uuid4().hex
    manifest_text = json.dumps(manifest, indent=4, ensure_ascii=False)
    files = {
        "firmware": firmware_path,
        "icon": icon_path,
        **{key: path for key, (path, _) in assets.items()},
    }
    files = {key: path for key, path in files.items() if key in manifest["artifacts"]}
    # The firmware is always sent, other files only if the website needs them.
    new_files = {
        key: path
        for key, path in files.items()
        if key == "firmware" or manifest["artifacts"][key]["sha256"] not in stored
    }
    body = build_multipart_body(manifest_text, new_files, boundary)
    check_upload_limits(
        limits, [path.stat().st_size for path in new_files.values()], len(body)
    )
    print(
        f"Sending {len(new_files)} of {len(files)} files, {len(body):,} bytes..."
    )
    request = urllib.request.Request(
        url,
        data=body,
        headers={
            "Accept": "application/json",
            "Content-Type": f"multipart/form-data; boundary={boundary}",
        },
        method="POST",
    )

    try:
        with urllib.request.urlopen(request, timeout=UPLOAD_TIMEOUT_SECONDS) as response:
            response_body = response.read()
    except urllib.error.HTTPError as error:
        response_body = error.read()
        try:
            payload = decode_json_response(response_body, "Upload")
        except PackageError:
            payload = {}
        message = response_message(payload) or str(error.reason)
        if error.code == 409:
            raise PackageError(f"Upload rejected: duplicate version conflict. {message}")
        raise PackageError(f"Upload failed (HTTP {error.code}): {message}")
    except urllib.error.URLError as error:
        raise PackageError(f"Website unavailable during upload: {error}")
    except OSError as error:
        raise PackageError(f"Website unavailable during upload: {error}")

    payload = decode_json_response(response_body, "Upload")
    if not isinstance(payload, dict):
        raise PackageError("Upload returned an unexpected JSON response.")
    if payload.get("ok") is not True and payload.get("success") is not True:
        message = response_message(payload) or "The website did not confirm success."
        lowered = message.lower()
        code = payload.get("code")
        if (
            code in ("duplicate_version", "version_conflict")
            or ("version" in lowered and
                ("duplicate" in lowered or "already exists" in lowered))
        ):
            raise PackageError(f"Upload rejected: duplicate version conflict. {message}")
        raise PackageError(f"Upload failed: {message}")
    return payload


def check_old_updaters(app_id):
    """Stop if a release could lock out devices that have an older App Update.

    Asks the website the way App Update 1.0.0 to 1.0.2 do. They must get a small
    answer for App Update itself, and no files of any other application.
    """
    for key in dict.fromkeys(["app_update", app_id]):
        for suffix in ("", "&limit=1"):
            request = urllib.request.Request(
                f"{WEBSITE_BASE_URL}/index.php?action=app&id="
                f"{urllib.parse.quote(key, safe='')}{suffix}",
                headers={"User-Agent": "ESP32HTTPClient"},
            )
            try:
                with urllib.request.urlopen(
                    request, timeout=HTTP_TIMEOUT_SECONDS
                ) as response:
                    body = response.read()
            except urllib.error.HTTPError as error:
                if error.code == 404:
                    continue  # not published yet
                raise PackageError(
                    f"Could not check older App Update versions (HTTP {error.code})."
                )
            except OSError as error:
                raise PackageError(f"Website unavailable: {error}")
            payload = decode_json_response(body, "Older App Update check")
            releases = payload.get("releases") if isinstance(payload, dict) else None
            expected = 1 if key == "app_update" else 0
            if (
                not isinstance(releases, list)
                or len(releases) != expected
                or len(body) > OLD_UPDATER_MAX_BYTES
            ):
                raise PackageError(
                    "Devices with an older App Update could crash on this website. "
                    "Upload src/cyd-web-app/index.php to the website first."
                )


def fetch_stored_files(hashes):
    """Ask the website which files it has. Returns (set of SHA256, limits).

    Returns (None, None) if its index.php is too old to answer.
    """
    request = urllib.request.Request(
        f"{WEBSITE_BASE_URL}/index.php?action=stored",
        data=urllib.parse.urlencode({"sha256": json.dumps(sorted(hashes))}).encode(),
        headers={"Accept": "application/json"},
        method="POST",
    )
    try:
        with urllib.request.urlopen(request, timeout=HTTP_TIMEOUT_SECONDS) as response:
            body = response.read()
    except urllib.error.HTTPError as error:
        raise PackageError(f"Could not check stored files (HTTP {error.code}).")
    except OSError as error:
        raise PackageError(f"Website unavailable: {error}")
    try:
        payload = json.loads(body)
    except ValueError:
        return None, None  # an older index.php answers with its catalog page
    if (
        not isinstance(payload, dict)
        or not isinstance(payload.get("stored"), list)
        or not isinstance(payload.get("limits"), dict)
    ):
        raise PackageError("The website returned an unexpected list of stored files.")
    return set(payload["stored"]) & set(hashes), payload["limits"]


def check_upload_limits(limits, sizes, total):
    """Stop before PHP would silently drop files that are over its limits."""
    if limits is None:
        return
    problems = []
    if len(sizes) > limits.get("max_file_uploads", len(sizes)):
        problems.append(
            f"max_file_uploads is {limits['max_file_uploads']}, "
            f"but {len(sizes)} files must be sent"
        )
    for name, needed in (
        ("upload_max_filesize", max(sizes)),
        ("post_max_size", total),
    ):
        if 0 < limits.get(name, 0) < needed:
            problems.append(
                f"{name} is {limits[name]:,} bytes, but {needed:,} are needed"
            )
    if problems:
        raise PackageError(
            "The website's PHP settings are too low: " + "; ".join(problems)
            + ". See src/cyd-web-app/README.md, PHP upload limits."
        )


def find_stored_files(assets, icon_source):
    """Return the SHA256 of files the website already has, and its limits."""
    icon = io.BytesIO()
    convert_icon(icon_source, icon)
    icon_hash = hashlib.sha256(icon.getvalue()).hexdigest()
    sizes = {icon_hash: len(icon.getvalue())}
    asset_hashes = [sha256_file(path) for path, _ in assets.values()]
    for digest, (path, _) in zip(asset_hashes, assets.values()):
        sizes[digest] = path.stat().st_size

    stored, limits = fetch_stored_files(sizes)
    if stored is None:
        if len(assets) + 2 > OLD_WEBSITE_MAX_ARTIFACTS:
            raise PackageError(
                f"The website's index.php is too old for {len(assets) + 2} files. "
                "Upload src/cyd-web-app/index.php to the website first."
            )
        print("The website cannot reuse files yet. Sending everything.")
        return set(), None
    if len(assets) + 2 > limits.get("max_artifacts", MAX_ARTIFACTS):
        raise PackageError(
            f"The website accepts {limits['max_artifacts']} files per release."
        )
    print(f"Files already on the website: {sum(h in stored for h in asset_hashes)}"
          f" of {len(assets)}" if assets else "No extra files to check.")
    # The firmware is always sent. It is not built yet, so count it as 1 byte.
    new_sizes = [
        sizes[digest] for digest in [icon_hash, *asset_hashes] if digest not in stored
    ]
    check_upload_limits(limits, new_sizes + [1], sum(new_sizes))
    return stored, limits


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


def promote_upload_package(staged_manifest, staged_firmware, staged_icon,
                          deploy_dir, app_id):
    images_dir = deploy_dir / "images"
    images_dir.mkdir(parents=True, exist_ok=True)
    destinations = (
        (staged_manifest, deploy_dir / f"{app_id}.json"),
        (staged_firmware, images_dir / f"{app_id}.bin"),
        (staged_icon, images_dir / f"{app_id}.bmp"),
    )
    try:
        for source, destination in destinations:
            os.replace(source, destination)
    except OSError as error:
        raise PackageError(f"Could not publish verified package files: {error}")


def main():
    parser = argparse.ArgumentParser(description="Build and package a CYD application.")
    parser.add_argument("application", help="application name or .cpp filename")
    parser.add_argument(
        "--upload",
        action="store_true",
        help="version, sign, verify, and publish the package to the website",
    )
    args = parser.parse_args()

    try:
        project_dir = Path.cwd().resolve()
        if not (project_dir / "platformio.ini").is_file():
            raise PackageError("Run this utility from the PlatformIO project directory.")

        source_path = resolve_source(args.application, project_dir)
        metadata = read_metadata(source_path)
        is_menu = metadata.get("CYD_APP_INSTALL_TO") == "menu"
        if is_menu and not args.upload:
            raise PackageError(
                "The menu is not installed from the SD card. Publish it with --upload, "
                "or install it by USB with: pio run -e menu -t upload"
            )
        icon_source = resolve_icon(metadata["CYD_APP_ICON"], project_dir)
        deploy_dir = Path.home() / "Desktop" / "DEPLOY"

        # Checked before anything is built or the source version is changed.
        assets = {}
        asset_path = metadata.get("CYD_APP_ASSETPATH")
        if asset_path is not None:
            try:
                assets = collect_assets(asset_path, deploy_dir)
            except PackageError as error:
                if args.upload:
                    raise
                print(f"WARNING: {error}", file=sys.stderr)

        if args.upload:
            parse_semantic_version(metadata["CYD_APP_VERSION"])
            print("Checking published versions...")
            published_versions = fetch_published_versions(
                metadata["CYD_APP_ID"]
            )
            if published_versions:
                latest_version = max(
                    published_versions, key=parse_semantic_version
                )
                print(f"Latest published version: {latest_version}")
            else:
                latest_version = None
                print("No published versions found.")

            # Also before the source version is changed.
            check_old_updaters(metadata["CYD_APP_ID"])
            stored_files, upload_limits = find_stored_files(assets, icon_source)

            source_version = metadata["CYD_APP_VERSION"]
            selected_version = select_upload_version(
                source_version, published_versions
            )
            print(f"Source version: {source_version}")
            print(f"Selected version: {selected_version}\n")
            if selected_version != source_version:
                print("Updating source version...")
                update_source_version(
                    source_path, source_version, selected_version
                )
                metadata = read_metadata(source_path)
                if metadata["CYD_APP_VERSION"] != selected_version:
                    raise PackageError(
                        "Could not verify the updated source version."
                    )
                print("Source version saved.\n")

        pio = find_platformio()
        global_options, environments = load_platformio_config(pio, project_dir)

        print("CYD PACKAGE UTILITY")
        print("-------------------\n")
        print(f"Application: {metadata['CYD_APP_NAME']}")
        print(f"Version:     {metadata['CYD_APP_VERSION']}")
        print(f"ID:          {metadata['CYD_APP_ID']}")
        if assets:
            report_assets(asset_path, assets)
        print()

        environment, environment_settings = select_environment(
            source_path, project_dir, global_options, environments
        )
        print("Building application...")
        build_output = run_build(pio, project_dir, environment)
        firmware_source = select_firmware(
            environment,
            environment_settings,
            global_options,
            build_output,
            project_dir,
        )

        if is_menu and firmware_source.stat().st_size > MENU_PARTITION_BYTES:
            raise PackageError(
                f"The menu is {firmware_source.stat().st_size:,} bytes, but its "
                f"partition has only {MENU_PARTITION_BYTES:,}."
            )

        images_dir = deploy_dir / "images"
        deploy_dir.mkdir(parents=True, exist_ok=True)
        images_dir.mkdir(parents=True, exist_ok=True)

        app_id = metadata["CYD_APP_ID"]
        firmware_destination = images_dir / f"{app_id}.bin"
        icon_destination = images_dir / f"{app_id}.bmp"
        manifest_destination = deploy_dir / f"{app_id}.json"

        if args.upload:
            print("Creating package...")
            with tempfile.TemporaryDirectory(
                prefix=f".{app_id}-package-", dir=deploy_dir
            ) as temporary_directory:
                staging_dir = Path(temporary_directory)
                staged_images_dir = staging_dir / "images"
                staged_images_dir.mkdir()
                staged_firmware = staged_images_dir / f"{app_id}.bin"
                staged_icon = staged_images_dir / f"{app_id}.bmp"
                staged_manifest = staging_dir / f"{app_id}.json"

                convert_icon(icon_source, staged_icon)
                shutil.copyfile(firmware_source, staged_firmware)

                print("Signing firmware...")
                firmware_digest, firmware_signature = run_signer(
                    staged_firmware
                )
                print("Verifying firmware signature...")
                verify_file_signature(
                    staged_firmware,
                    firmware_digest,
                    firmware_signature,
                    "firmware",
                )

                manifest = create_upload_manifest(
                    metadata,
                    staged_firmware,
                    staged_icon,
                    firmware_digest,
                    firmware_signature,
                    assets,
                )
                release_payload_path = staging_dir / "release-signature-input.bin"
                release_payload_path.write_bytes(
                    release_signature_payload(manifest)
                )
                print("Signing release manifest...")
                release_digest, release_signature = run_signer(
                    release_payload_path, "release manifest"
                )
                print("Verifying release manifest signature...")
                verify_file_signature(
                    release_payload_path,
                    release_digest,
                    release_signature,
                    "release manifest",
                )
                manifest["release_signature"] = release_signature

                staged_manifest.write_text(
                    json.dumps(manifest, indent=4, ensure_ascii=False) + "\n",
                    encoding="utf-8",
                )
                if not is_menu:
                    verify_package(
                        staged_manifest,
                        staged_firmware,
                        staged_icon,
                        staged_firmware.stat().st_size,
                        firmware_digest,
                    )
                _, validated_release_signature = verify_upload_package(
                    staged_manifest,
                    staged_firmware,
                    staged_icon,
                    app_id,
                    metadata["CYD_APP_VERSION"],
                    assets,
                )
                if validated_release_signature != release_signature:
                    raise PackageError(
                        "Upload manifest release signature changed during packaging."
                    )
                print("Package verification successful.\n")

                # Only replace the previous local package after every staged
                # artifact, manifest field, and signature has been verified.
                # The menu is not put in DEPLOY: its manifest on an SD card tells
                # App Update that this version is already on the device.
                if is_menu:
                    firmware_destination = staged_firmware
                    icon_destination = staged_icon
                else:
                    promote_upload_package(
                        staged_manifest,
                        staged_firmware,
                        staged_icon,
                        deploy_dir,
                        app_id,
                    )

                print("Uploading package...")
                upload_response = upload_package(
                    manifest,
                    firmware_destination,
                    icon_destination,
                    assets,
                    stored_files,
                    upload_limits,
                )

            print("Upload successful.")
            server_message = response_message(upload_response)
            if server_message:
                print(server_message)
            print(f"\nApplication: {metadata['CYD_APP_NAME']}")
            print(f"Version: {metadata['CYD_APP_VERSION']}")
            print("PACKAGE SUCCESSFUL")
            if is_menu:
                return 0
            print(display_path(manifest_destination))
            print(display_path(firmware_destination))
            print(display_path(icon_destination))
            return 0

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
