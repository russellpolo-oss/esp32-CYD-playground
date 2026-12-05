import argparse
import csv
from pathlib import Path
import shutil
import subprocess
import sys


EXPECTED_PARTITIONS = {
    "otadata": ("data", "ota"),
    "selector": ("app", "factory"),
    "ota_0": ("app", "ota_0"),
}


def read_ota_metadata_region(partition_table):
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

    try:
        offset = int(found["otadata"][3], 0)
        size = int(found["otadata"][4], 0)
    except ValueError as error:
        raise RuntimeError("The otadata offset or size is invalid.") from error

    if offset % 0x1000 or size == 0 or size % 0x1000:
        raise RuntimeError(
            "The otadata region must be non-empty and flash-sector aligned."
        )
    return offset, size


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
    partition_table, partition_binary, uploader, port, baud, before, after
):
    offset, size = read_ota_metadata_region(partition_table)
    partition_binary = Path(partition_binary)
    if not partition_binary.is_file() or partition_binary.stat().st_size == 0:
        raise RuntimeError(f"Built partition table binary not found: {partition_binary}")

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

    print("Writing factory-selector partition table to flash at 0x8000.")
    table_result = subprocess.run(
        common_args + ["write-flash", "0x8000", str(partition_binary)],
        check=False,
    )
    if table_result.returncode != 0:
        raise RuntimeError("Could not write the factory-selector partition table.")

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


def after_menu_upload(source, target, environment):
    configured_table = environment.GetProjectOption("board_build.partitions", "")
    if not configured_table:
        raise RuntimeError("The menu environment has no partition table configured.")

    partition_table = Path(environment.subst(configured_table))
    if not partition_table.is_absolute():
        partition_table = Path(environment.subst("$PROJECT_DIR")) / partition_table
    if not partition_table.is_file():
        raise RuntimeError(f"Partition table not found: {partition_table}")

    port = environment.subst("$UPLOAD_PORT").strip()
    if not port:
        raise RuntimeError(
            "Upload succeeded, but no serial port is available to reset boot metadata."
        )

    uploader = Path(environment.subst("$UPLOADER"))
    if not uploader.is_file() and not uploader.suffix:
        uploader = uploader.with_suffix(".exe")
    if not uploader.is_file():
        raise RuntimeError(f"PlatformIO esptool executable not found: {uploader}")

    partition_binary = Path(environment.subst("$BUILD_DIR")) / "partitions.bin"
    board = environment.BoardConfig()
    set_factory_boot(
        partition_table,
        partition_binary,
        uploader,
        port,
        environment.subst("$UPLOAD_SPEED"),
        board.get("upload.before_reset", "default-reset"),
        board.get("upload.after_reset", "hard-reset"),
    )


def run_standalone():
    project_dir = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(
        description="Clear OTA boot metadata so the factory selector boots."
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
    env.AddPostAction("upload", after_menu_upload)
