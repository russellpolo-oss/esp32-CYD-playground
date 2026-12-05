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

The utility builds the project with PlatformIO, then places the application
manifest and images in `~/Desktop/DEPLOY/`. The `DEPLOY` directory mirrors the
files and folder structure to copy to the SD card:

```text
DEPLOY/
    paperdoll.json
    images/
        paperdoll.bin
        paperdoll.bmp
```
