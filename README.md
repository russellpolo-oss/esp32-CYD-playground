# CYD Application Packaging

## Requirements

- Python 3
- Pillow: `python -m pip install Pillow`
- PlatformIO Core CLI, with the `pio` command available
- For `--upload`, the `cryptography` package used by `cyd-sign.py` and
  `cyd-verify.py`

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

## Include SD card files

An application that needs files on the SD card can name their folder next to its
other metadata:

```cpp
#define CYD_APP_ASSETPATH  "/AR"
```

Put the files in the matching folder in `DEPLOY`, for example
`~/Desktop/DEPLOY/AR/puppy/idle.gif`. `--upload` then signs and uploads everything
in that folder with the application, and App Update restores each file to the same
place on the SD card. Every file in the folder is published, so keep drafts
elsewhere. Without `--upload` the files are already in `DEPLOY` and only need to be
copied to the SD card with the rest.

The website accepts 100 files per release, including the firmware and icon. Files it
already has from an earlier release are not sent again; only the firmware always is.
Files are compared by content, so changed files are sent even if the name is the same.

## Publish a release

Add `--upload` to the normal package command. The local Ed25519 private key
must be present beside the signing scripts:

```powershell
python cyd-package.py --upload paperdoll
```

Upload mode checks published releases at `https://kangry.com/cyd-apps/`, selects
a semantic version, and permanently updates `CYD_APP_VERSION` in the
application source when an increment is needed. It then builds only that
application's PlatformIO environment, creates and verifies the package, signs
the firmware and complete release manifest with `cyd-sign.py`, verifies both
with `cyd-verify.py`, and uploads only after local verification succeeds. The
manifest signature authenticates release metadata and artifact hashes; the
firmware signature independently authenticates the firmware bytes. The private
signing key must remain in `cyd_signing_private.pem` beside the scripts; it is
ignored by Git and is never uploaded. The corresponding public key must be
available as `cyd_signing_public.pem` for local verification and on the
webserver for upload verification.

The uploaded manifest contains the website's `artifacts` structure and retains
the legacy package fields for compatibility with existing consumers. Without
`--upload`, the utility continues to create the existing unsigned SD-card
package and does not contact the website. The lookup response must provide a
`releases` array (top-level, under `app`, or under `data`), and upload success
must be confirmed with `"ok": true` or `"success": true`.

## Factory selector upload

Build and upload the selector with the `menu` environment:

```text
pio run -e menu
pio run -e menu -t upload
```

The upload also builds App Update and installs it in the app partition, replacing the
app that was there. After a successful `menu` upload, the upload hook explicitly writes
the built partition table and App Update, and clears the OTA boot-metadata region. The
ESP32 bootloader then starts the factory selector on the next reset. Other PlatformIO
environments are unchanged.

The menu remembers the installed app in NVS, in the namespace `cyd-menu`. The upload does
not write there, because NVS also holds the saved Wi-Fi passwords. Instead it leaves a
record in the last 4 KB of the app partition. At its next start the menu checks it, saves
App Update as the installed app in NVS, and erases the record.

An installed app that is not on the SD card is listed first in the menu and can be
launched. So a new device with an empty SD card can start App Update, which offers only
itself until it is on the SD card, and then all other apps.

If needed, perform that final step manually after uploading the menu firmware and
building App Update with `pio run -e app-update`:

```text
python scripts/set_factory_boot.py --port COM5
```

Replace `COM5` with the device's serial port.

The menu can also be updated without USB. Publish it with:

```text
python cyd-package.py --upload menu
```

`#define CYD_APP_INSTALL_TO "menu"` in `src/menu.cpp` adds the signed flag
`"install_to": "menu"` to the manifest. App Update then writes the firmware to the menu
partition instead of the SD card, and saves only `menu.json` there to remember the
version. The first menu on a device still has to be installed by USB, because that also
writes the partition table. The menu can be at most 384 KB.

If the power fails while the menu is written, the device starts App Update again. Install
the menu once more from there before returning to it.

## App updater

Build the SD-card app updater with `pio run -e app-update` and upload it with
`pio run -e app-update -t upload`. It uses the saved Wi-Fi credentials and
mounted SD card (see below if there are none), then loads the app catalog. The default `UPDATED`
view lists installed apps with newer releases;
`NEW` shows apps without a root manifest on the SD card, and `ALL` shows every
catalog app. While App Update itself has no manifest on the SD card, it is the only app
offered. Downloads are SHA-256 checked before replacing files.
When an app is selected for installation, its release and firmware signatures are verified using the public key embedded in
`src/app-update.cpp`. Manifests are saved in the SD-card root, and artifact
paths follow the signed manifest.

If no saved network works, App Update lists the networks it finds and asks for the
password with the on-screen keyboard. After a successful login it saves the network the
same way as WiFi Login: in NVS, next to the networks already there, and as readable text
in `wifi-logins.txt` on the SD card.
