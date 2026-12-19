# CYD Application Packaging

## Requirements

- Python 3
- Pillow: `python -m pip install Pillow`
- PlatformIO Core CLI, with the `pio` command available

## Application metadata

Each packageable application source file must define these four quoted strings:

```cpp
#define CYD_APP_NAME       "Paper Doll"
#define CYD_APP_VERSION    "1.0.0"
#define CYD_APP_ICON       "art/paperdoll.jpg"
#define CYD_APP_ID         "paperdoll"
```

The icon path is relative to the PlatformIO project directory. JPG, JPEG, PNG,
BMP, and WebP icons are supported.

## Run

Run the utility from the PlatformIO project directory:

```text
python cyd-package.py paperdoll
python cyd-package.py paperdoll.cpp
```

The utility builds only the PlatformIO environment that includes the requested
application source, then places the application manifest and images in
`~/Desktop/DEPLOY/`. PlatformIO's incremental build is used, so an unchanged
application that was already built does not need to be rebuilt. The `DEPLOY`
directory mirrors the files and folder structure to copy to the SD card:

```text
DEPLOY/
    paperdoll.json
    images/
        paperdoll.bin
        paperdoll.bmp
```

## Factory selector upload

Build and upload the selector with the `menu` environment:

```text
pio run -e menu
pio run -e menu -t upload
```

After a successful `menu` upload, the upload hook explicitly writes the built
partition table and clears its OTA boot-metadata region. The ESP32 bootloader
then starts the factory selector on the next reset. Other PlatformIO
environments are unchanged.

If needed, perform that final partition-table and boot-metadata step manually
after uploading the menu firmware:

```text
python scripts/set_factory_boot.py --port COM5
```

Replace `COM5` with the device's serial port.
