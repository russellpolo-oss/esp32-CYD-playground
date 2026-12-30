# CYD Web Repository

## Requirements

- PHP 8.1 or later
- MariaDB 10.5+ (MySQL-compatible)
- PHP extensions: PDO, pdo_mysql, fileinfo, sodium
- HTTPS enabled on the public website

## 1. Create the database

Edit `create_database.sql` and replace the database password placeholder.
Run it using a MariaDB administrator account, for example:

```bash
mariadb -u root -p < create_database.sql
```

The SQL creates:
- `cyd_apps`: one record per application
- `cyd_releases`: one record per application/version
- `cyd_artifacts`: BLOB content and metadata for each release component

`index.php` creates `cyd_devices` and `cyd_device_data` itself, see section 7.

## 2. Configure PHP

Copy `config.php.example` to `config.php` and edit:
- `db_dsn`
- `db_user`
- `db_pass`
- `public_key_file`

Put `config.php` outside the public web root if possible. If it must be in the web root,
configure the web server to deny direct access to it.

The public key file should be readable by the PHP process. The matching private key is
used locally by `cyd-package.py` to sign firmware and release manifests and must never be
copied to the website.

## 3. PHP upload limits

Set PHP's `upload_max_filesize` and `post_max_size` high enough for your largest package.
For example:

```ini
upload_max_filesize = 32M
post_max_size = 40M
max_file_uploads = 100
```

PHP drops files over `max_file_uploads` without an error, so it must be at least the
number of files in your largest first upload. On shared hosting these settings usually go
in a `.user.ini` file next to `index.php` and can take a few minutes to become active.
`cyd-package.py` checks them before it uploads. A release can have at most 100 files,
set by `MAX_ARTIFACTS` in `index.php`.

The PHP config's `max_artifact_bytes` is a per-artifact limit. The web server may impose
an additional request-body limit.

## 4. Endpoints

- `GET index.php` — HTML catalog
- `GET index.php?app=paperdoll` — HTML application details and artifact links
- `GET index.php?action=catalog` — catalog JSON
- `GET index.php?action=app&id=paperdoll` — application/release JSON
- `GET index.php?action=app&id=paperdoll&limit=1` — the same with only the newest release,
  small enough for App Update when `&compact=1` is added
- `GET index.php?action=manifest&release_id=1` — original stored manifest
- `GET index.php?action=download&artifact_id=1` — artifact download
- `POST index.php?action=stored` — takes a JSON list of SHA256 values in the form field
  `sha256` and returns the ones already stored, with the PHP upload limits
- `POST index.php?action=upload` — signature-authenticated multipart upload
- `POST index.php?action=sync` — backup and sharing of the data on a device, section 7

## 5. Upload request format

Use HTTPS and send:

```text
Content-Type: multipart/form-data
```

Multipart fields:
- `manifest`: complete JSON manifest as a text field
- `artifact_firmware`: firmware binary
- `artifact_icon`: icon file (if declared in manifest)
- `artifact_<key>`: one file for every other artifact key declared in manifest

Any artifact except the firmware can be left out if the server already has a file with the
same SHA256 and size. The server then copies it from the earlier release.

The manifest must include a Base64 Ed25519 `release_signature`. To produce the bytes it
authenticates, remove only the top-level `release_signature` field, recursively sort
object keys, encode compact UTF-8 JSON without escaping Unicode or `/`, then prefix the
bytes with `CYD-RELEASE-V1` followed by a NUL byte. The Ed25519 signature is over the
raw 32-byte SHA256 digest of that prefixed payload.

The manifest's `artifacts` object must contain an entry for every artifact, uploaded or not.
Each entry requires `file`, `size`, and `sha256`. The firmware entry additionally requires
`signature`, which is Base64 Ed25519 over the raw 32-byte SHA256 digest of the firmware.

Example firmware manifest entry:

```json
"firmware": {
  "file": "paperdoll.bin",
  "size": 1250000,
  "sha256": "64 hexadecimal characters",
  "signature": "Base64 Ed25519 signature"
}
```

Every artifact's size and SHA256 are independently checked. The release manifest and
firmware signatures are verified against the configured public key. Only after all checks
pass is the release stored in a single database transaction.

### Menu releases

A release with `"install_to": "menu"` has one artifact, the firmware, which App Update
1.0.6 and later write to the menu partition. It has no `imagefile`, `icon`, `image_size`
and `sha256` fields at the top level. App Update 1.0.5 and earlier require them and so
refuse the release, instead of saving the menu as an application. Do not add them.

## 6. Older App Update versions

A device must always be able to install a newer App Update, whatever version it has.
App Update 1.0.0 to 1.0.2 load the details of every application at startup and crash if
these do not fit in memory. The website therefore recognises the version that asks:

| App Update | Request | Gets |
| --- | --- | --- |
| 1.0.0 to 1.0.2 | no `compact` (counts as `api` 0) | only App Update |
| 1.0.3 | `compact=1` (counts as `api` 1) | all applications |
| 1.0.4 and later | `compact=1&api=2` | all applications |

From 1.0.5, App Update lists the applications from the `catalog` response alone, with
`&api=2`. It loads an application's files and verifies its signatures when the user
installs it.

Devices are recognised by their user agent, `ESP32HTTPClient`. Browsers and
`cyd-package.py` get the full data.

Rules for later changes:
- If a change can break App Update versions in use, raise `UPDATER_API` in
  `src/app-update.cpp` and set `MIN_UPDATER_API` in `index.php` to the same number.
  Older versions then list only App Update until it is updated.
- Never change the `catalog` and `download` responses, or the release format of App
  Update itself, in a way that older versions cannot read. Do not add files to App Update.
- Do not change the signing key. Older versions accept only the current one.
- Upload `index.php` before publishing. `cyd-package.py` refuses to publish if the website
  could crash an older App Update.

From 1.0.4, App Update also skips an application that does not fit in memory, and lists
only itself after a crash.

## 7. Backup and sharing of device data

After it connects, App Update sends the Wi-Fi passwords and the game data in the device's
storage (NVS) to `action=sync`. The settings of the menu and the system are left out. The
answer contains what the device can use:

| Data | Stored | Sent back |
| --- | --- | --- |
| Wi-Fi passwords | one row per network and password | the current password of every network of the family |
| High scores | one row per score | the best 10 of the family for each game |
| Other game data | one row per change | only to the same device, which asks before it restores something it has lost |

Only approved devices take part, see below. Everything is in the table `cyd_device_data`, with the family code, the MAC address of the
device and the time. Rows are only added, never changed or deleted. A value that is there
already is not stored again.

The first request creates the tables. The database user needs the `CREATE` permission for
that. If it does not have it, run this as an administrator:

```sql
GRANT CREATE ON cyd_repository.* TO 'cyd_repo_user'@'localhost';
```

**Current password.** If devices know different passwords for a network, the latest one that
a device has really connected with is used (`verified` = 1).

**High scores.** A game takes part if it stores its list as the blob `scores` in its own
namespace: up to 10 entries of 24 bytes with `char name[13]`, 3 unused bytes,
`uint32_t score` and `uint32_t seconds`, best score first and score 0 for an empty place.
See `HighScore` in `src/blaster_ads1115.cpp`. An equal name, score and time counts as the
same result.

**Approving devices.** The family code is in the public source code, so it does not protect
anything. The table `cyd_devices` lists the devices that have run App Update, and only the
ones you trust can store or get data. Copy `devices.php` next to `index.php` and run it on
the server:

```bash
php devices.php                  # lists the devices and asks what to change
php devices.php list
php devices.php trust 3          # number in the list, or the MAC address
php devices.php untrust 3
```

App Update shows the MAC address of a device that is not approved yet. Run App Update on it
again after you have approved it.

A MAC address can be copied, so each device also makes a random key and keeps it in its
storage. The table contains the hash of the key. If the storage was erased, the device has
a new key and is listed again as a new one, which has to be approved. It then gets its own
backup, because that belongs to the MAC address.

A device that is not trusted any more keeps the passwords it already has. Change them on
your router if the device was lost.

`family_codes` in `config.php` lists the families that can use the website. Without it, only
`polo` can.

## Important security notes

- `cyd_device_data` contains readable Wi-Fi passwords. Protect the database and its backups.

- Use HTTPS for uploads and public downloads.
- Keep the private signing key off the server.
- Protect `config.php` and database credentials.
- Upload authorization is proof of possession of the private signing key: the server
  verifies the signed release manifest and firmware with its configured public key.
- The server stores artifact bytes in MariaDB LONGBLOB columns. Ensure database backups
  include these tables.
- The public catalog chooses the latest uploaded release, not semantic-version sorting.
  Since re-uploading an existing version is prohibited, this gives a deterministic latest
  release for the current workflow.
