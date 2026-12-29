"""After a USB upload of the menu: install App Update and start the menu.

NVS is never written or erased, because it holds the saved Wi-Fi passwords. The menu
itself saves App Update as the installed app there, from the record that this script
writes to the last sector of the app partition.
"""

import argparse
import csv
import hashlib
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys


EXPECTED_PARTITIONS = {
    "otadata": ("data", "ota"),
    "selector": ("app", "factory"),
    "ota_0": ("app", "ota_0"),
}


APP_UPDATE_ENVIRONMENT = "app-update"
SECTOR_BYTES = 0x1000
# Must match SelectorUsbRecord in src/menu.cpp: magic, image size, ID, name, version
# and SHA256. Texts end with a zero byte.
USB_RECORD = struct.Struct("<8sI32s64s24s65s")
USB_RECORD_MAGIC = b"CYDUSB01"


def read_partitions(partition_table):
    found = {}
    with Path(partition_table).open("r", encoding="utf-8", newline="") as file:
        for row in csv.reader(file):
            fields = [field.strip() for field in row]
            if not fields or fields[0].startswith("#"):
                continue
            name = fields[0]
            if name not in EXPECTED_PARTITIONS:
                continue
            if len(fields) < 5:
                raise RuntimeError(f"Malformed partition entry for {name}.")
            if tuple(fields[1:3]) != EXPECTED_PARTITIONS[name]:
                raise RuntimeError(f"Unexpected partition type for {name}.")
            found[name] = fields

    missing = set(EXPECTED_PARTITIONS) - set(found)
    if missing:
        raise RuntimeError(
            "Factory boot reset requires partitions: "
            + ", ".join(sorted(missing))
        )

    regions = {}
    for name, fields in found.items():
        try:
            offset = int(fields[3], 0)
            size = int(fields[4], 0)
        except ValueError as error:
            raise RuntimeError(f"The {name} offset or size is invalid.") from error
        if offset % SECTOR_BYTES or size == 0 or size % SECTOR_BYTES:
            raise RuntimeError(
                f"The {name} region must be non-empty and flash-sector aligned."
            )
        regions[name] = (offset, size)
    return regions


def read_app_metadata(source_path):
    source = Path(source_path).read_text(encoding="utf-8")
    values = []
    for key in ("CYD_APP_ID", "CYD_APP_NAME", "CYD_APP_VERSION"):
        match = re.search(rf'^\s*#define\s+{key}\s+"([^"\\]+)"', source, re.MULTILINE)
        if not match:
            raise RuntimeError(f"{key} was not found in {source_path}.")
        values.append(match.group(1))
    return values


def create_usb_record(source_path, firmware, partition_size):
    """Create the record that tells the menu which app was installed over USB."""
    if not firmware or firmware[0] != 0xE9:
        raise RuntimeError("The App Update firmware is not a valid ESP32 image.")
    if len(firmware) > partition_size - SECTOR_BYTES:
        raise RuntimeError("The App Update firmware is too large for the app partition.")
    texts = read_app_metadata(source_path) + [hashlib.sha256(firmware).hexdigest()]
    texts = [text.encode("utf-8") for text in texts]
    for text, capacity in zip(texts, (32, 64, 24, 65)):
        if len(text) >= capacity:
            raise RuntimeError(f"App Update metadata is too long: {text.decode()}")
    return USB_RECORD.pack(USB_RECORD_MAGIC, len(firmware), *texts)


def find_esptool():
    installed = shutil.which("esptool")
    if installed:
        return installed

    package_dir = Path.home() / ".platformio" / "packages" / "tool-esptool"
    candidates = [package_dir / "esptool.exe", package_dir / "esptool"]
    for candidate in candidates:
        if candidate.is_file():
            return str(candidate)
    raise RuntimeError("Could not find esptool. Install PlatformIO Core first.")


def set_factory_boot(
    partition_table, partition_binary, app_source, app_binary,
    uploader, port, baud, before, after
):
    regions = read_partitions(partition_table)
    offset, size = regions["otadata"]
    app_offset, app_size = regions["ota_0"]
    partition_binary = Path(partition_binary)
    if not partition_binary.is_file() or partition_binary.stat().st_size == 0:
        raise RuntimeError(f"Built partition table binary not found: {partition_binary}")

    app_binary = Path(app_binary)
    if not app_binary.is_file():
        raise RuntimeError(
            f"App Update is not built: {app_binary}. "
            f"Run: pio run -e {APP_UPDATE_ENVIRONMENT}"
        )
    record_path = app_binary.with_name("usb-install.bin")
    record_path.write_bytes(
        create_usb_record(app_source, app_binary.read_bytes(), app_size)
    )
    record_offset = app_offset + app_size - SECTOR_BYTES

    common_args = [
        str(uploader),
        "--chip",
        "esp32",
        "--port",
        port,
        "--baud",
        str(baud),
        "--before",
        before,
        "--after",
        after,
    ]

    print(
        "Writing factory-selector partition table to flash at 0x8000 "
        f"and App Update to the app partition at {hex(app_offset)}."
    )
    write_result = subprocess.run(
        common_args + [
            "write-flash",
            "0x8000", str(partition_binary),
            hex(app_offset), str(app_binary),
            hex(record_offset), str(record_path),
        ],
        check=False,
    )
    if write_result.returncode != 0:
        raise RuntimeError("Could not write the partition table and App Update.")

    print(
        "Clearing OTA boot metadata at "
        f"{hex(offset)} ({hex(size)} bytes) so the factory selector boots."
    )
    metadata_result = subprocess.run(
        common_args + ["erase-region", hex(offset), hex(size)],
        check=False,
    )
    if metadata_result.returncode != 0:
        raise RuntimeError("Could not clear the OTA boot metadata.")

    print("Factory selector selected for the next boot.")


def before_menu_upload(source, target, env):
    # Before anything is written, so that a failed build leaves the device unchanged
    print("Building App Update, which is installed together with the menu.")
    result = subprocess.run(
        [
            env.subst("$PYTHONEXE"), "-m", "platformio", "run",
            "-e", APP_UPDATE_ENVIRONMENT,
            "-d", env.subst("$PROJECT_DIR"),
        ],
        check=False,
    )
    if result.returncode != 0:
        raise RuntimeError("App Update could not be built. Nothing was uploaded.")


def after_menu_upload(source, target, env):
    configured_table = env.GetProjectOption("board_build.partitions", "")
    if not configured_table:
        raise RuntimeError("The menu environment has no partition table configured.")

    partition_table = Path(env.subst(configured_table))
    if not partition_table.is_absolute():
        partition_table = Path(env.subst("$PROJECT_DIR")) / partition_table
    if not partition_table.is_file():
        raise RuntimeError(f"Partition table not found: {partition_table}")

    port = env.subst("$UPLOAD_PORT").strip()
    if not port:
        raise RuntimeError(
            "Upload succeeded, but no serial port is available to reset boot metadata."
        )

    uploader = Path(env.subst("$UPLOADER"))
    if not uploader.is_file() and not uploader.suffix:
        uploader = uploader.with_suffix(".exe")
    if not uploader.is_file():
        raise RuntimeError(f"PlatformIO esptool executable not found: {uploader}")

    build_dir = Path(env.subst("$BUILD_DIR"))
    partition_binary = build_dir / "partitions.bin"
    board = env.BoardConfig()
    set_factory_boot(
        partition_table,
        partition_binary,
        Path(env.subst("$PROJECT_DIR")) / "src" / "app-update.cpp",
        build_dir.parent / APP_UPDATE_ENVIRONMENT / "firmware.bin",
        uploader,
        port,
        env.subst("$UPLOAD_SPEED"),
        board.get("upload.before_reset", "default-reset"),
        board.get("upload.after_reset", "hard-reset"),
    )


def run_standalone():
    project_dir = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(
        description="Install App Update and clear OTA boot metadata so the menu boots."
    )
    parser.add_argument("--port", required=True, help="ESP32 serial port, e.g. COM5")
    parser.add_argument("--baud", default="460800", help="esptool baud rate")
    parser.add_argument(
        "--partition-table",
        type=Path,
        default=project_dir / "partitions_menu.csv",
        help="partition table to read (defaults to partitions_menu.csv)",
    )
    parser.add_argument(
        "--partition-binary",
        type=Path,
        default=project_dir / ".pio" / "build" / "menu" / "partitions.bin",
        help="built partition table binary (defaults to the menu build output)",
    )
    args = parser.parse_args()

    partition_table = args.partition_table
    if not partition_table.is_absolute():
        partition_table = project_dir / partition_table
    partition_binary = args.partition_binary
    if not partition_binary.is_absolute():
        partition_binary = project_dir / partition_binary

    try:
        set_factory_boot(
            partition_table,
            partition_binary,
            project_dir / "src" / "app-update.cpp",
            project_dir / ".pio" / "build" / APP_UPDATE_ENVIRONMENT / "firmware.bin",
            find_esptool(),
            args.port,
            args.baud,
            "default-reset",
            "hard-reset",
        )
    except (OSError, RuntimeError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1
    return 0


try:
    Import("env")
except NameError:
    if __name__ == "__main__":
        raise SystemExit(run_standalone())
    raise
else:
    env.AddPreAction("upload", before_menu_upload)
    env.AddPostAction("upload", after_menu_upload)
