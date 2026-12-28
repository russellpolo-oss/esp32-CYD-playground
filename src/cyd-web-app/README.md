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

## Important security notes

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
