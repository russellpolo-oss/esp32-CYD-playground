<?php
declare(strict_types=1);

/*
 * CYD public application repository
 *
 * Routes:
 *   GET  /index.php                  Catalog (default)
 *   GET  /index.php?app=paperdoll    Application details
 *   GET  /index.php?action=catalog   Catalog JSON
 *   GET  /index.php?action=app&id=paperdoll
 *   GET  /index.php?action=app&id=paperdoll&limit=1   Newest release only
 *   GET  /index.php?action=app&id=paperdoll&limit=1&compact=1   Only what App Update needs
 *   GET  /index.php?action=manifest&release_id=123
 *   GET  /index.php?action=download&artifact_id=456
 *   POST /index.php?action=stored    Which files are already stored, and the upload limits
 *   POST /index.php?action=upload    Multipart upload API
 *
 * Upload multipart fields:
 *   manifest             JSON manifest text
 *   artifact_firmware    Firmware binary
 *   artifact_icon        Icon file
 *   artifact_<key>       One upload field for each manifest artifacts key
 *
 * Every artifact except the firmware can be left out if the server already has a file
 * with the same SHA256 and size. It is then copied from the earlier release.
 *
 * The firmware signature is Base64 Ed25519 over the RAW 32-byte SHA256 digest.
 */

const MAX_ARTIFACTS = 100; // per release, including the firmware and icon

/*
 * App Update on devices in use must always be able to install a newer App Update.
 * Versions that ask with a lower "api" number than this are offered only App Update,
 * in the small format that every version understands. See README.md, section 6.
 */
const MIN_UPDATER_API = 1;
const UPDATER_APP_KEY = 'app_update';

$configFile = getenv('CYD_CONFIG_FILE') ?: (__DIR__ . '/config.php');
if (!is_file($configFile)) {
    http_response_code(500);
    exit('Server configuration is missing. Copy config.php.example to config.php and edit it.');
}
$config = require $configFile;

function db(array $config): PDO {
    return new PDO($config['db_dsn'], $config['db_user'], $config['db_pass'], [
        PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION,
        PDO::ATTR_DEFAULT_FETCH_MODE => PDO::FETCH_ASSOC,
        PDO::ATTR_EMULATE_PREPARES => false,
    ]);
}

function jsonResponse(array $data, int $status = 200, bool $compact = false): never {
    $json = (string)json_encode($data, JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE |
        ($compact ? 0 : JSON_PRETTY_PRINT));
    http_response_code($status);
    header('Content-Type: application/json; charset=utf-8');
    header('Content-Length: ' . strlen($json));
    header('Cache-Control: no-store');
    echo $json;
    exit;
}

function h(?string $value): string {
    return htmlspecialchars((string)$value, ENT_QUOTES | ENT_SUBSTITUTE, 'UTF-8');
}

function fail(string $message, int $status = 400): never {
    jsonResponse(['ok' => false, 'error' => $message], $status);
}

function loadRawEd25519PublicKey(string $path): string {
    if (!is_file($path) || !is_readable($path)) {
        throw new RuntimeException('Configured public key file is missing or unreadable.');
    }
    $pem = file_get_contents($path);
    if ($pem === false) {
        throw new RuntimeException('Could not read public key.');
    }

    // Ed25519 SubjectPublicKeyInfo DER prefix, followed by the 32-byte raw key.
    $body = preg_replace('/-----BEGIN PUBLIC KEY-----|-----END PUBLIC KEY-----|\s+/', '', $pem);
    $der = base64_decode((string)$body, true);
    $prefix = hex2bin('302a300506032b6570032100');

    if ($der === false || strlen($der) !== 44 ||
        !str_starts_with($der, $prefix)) {
        throw new RuntimeException('Public key is not a supported Ed25519 SubjectPublicKeyInfo PEM.');
    }
    return substr($der, -SODIUM_CRYPTO_SIGN_PUBLICKEYBYTES);
}

function canonicalizeJsonValue(mixed $value): mixed {
    if ($value instanceof stdClass) {
        $properties = get_object_vars($value);
        ksort($properties, SORT_STRING);
        $canonical = new stdClass();
        foreach ($properties as $key => $child) {
            $canonical->{(string)$key} = canonicalizeJsonValue($child);
        }
        return $canonical;
    }
    if (is_array($value)) {
        return array_map('canonicalizeJsonValue', $value);
    }
    return $value;
}

function releaseSigningMessage(stdClass $manifest): string {
    $unsignedManifest = clone $manifest;
    unset($unsignedManifest->release_signature);

    $canonicalManifest = canonicalizeJsonValue($unsignedManifest);
    $json = json_encode(
        $canonicalManifest,
        JSON_UNESCAPED_SLASHES |
        JSON_UNESCAPED_UNICODE |
        JSON_UNESCAPED_LINE_TERMINATORS |
        JSON_THROW_ON_ERROR
    );
    if (!is_string($json)) {
        throw new RuntimeException('Could not encode canonical release manifest.');
    }
    return "CYD-RELEASE-V1\x00" . $json;
}

function validateId(string $id): bool {
    return (bool)preg_match('/^[A-Za-z0-9][A-Za-z0-9_-]{0,63}$/', $id);
}

function validateSha256(mixed $value): bool {
    return is_string($value) && (bool)preg_match('/^[a-fA-F0-9]{64}$/', $value);
}

// Bytes in a php.ini size such as "40M". 0 means no limit.
function iniBytes(string $name): int {
    $value = trim((string)ini_get($name));
    $factor = match (strtoupper(substr($value, -1))) {
        'K' => 1024,
        'M' => 1024 ** 2,
        'G' => 1024 ** 3,
        default => 1,
    };
    return max(0, (int)$value * $factor);
}

// Returns the ID of a stored file that is not firmware, or null.
function findStoredArtifact(PDO $pdo, string $sha256, ?int $size = null): ?int {
    $stmt = $pdo->prepare(
        "SELECT id FROM cyd_artifacts
         WHERE sha256 = ? AND artifact_key <> 'firmware'" .
        ($size === null ? '' : ' AND byte_size = ' . $size) . ' LIMIT 1'
    );
    $stmt->execute([strtolower($sha256)]);
    $id = $stmt->fetchColumn();
    return $id === false ? null : (int)$id;
}

// Tells cyd-package.py which files it does not have to upload again.
function storedArtifacts(PDO $pdo): never {
    $hashes = json_decode((string)($_POST['sha256'] ?? ''), true);
    if (!is_array($hashes) || count($hashes) > MAX_ARTIFACTS) {
        fail('Expected a JSON list of SHA256 values.');
    }
    $stored = [];
    foreach ($hashes as $hash) {
        if (!validateSha256($hash)) fail('Invalid SHA256.');
        if (findStoredArtifact($pdo, $hash) !== null) $stored[] = strtolower($hash);
    }
    jsonResponse([
        'ok' => true,
        'stored' => $stored,
        'limits' => [
            'max_artifacts' => MAX_ARTIFACTS,
            'max_file_uploads' => (int)ini_get('max_file_uploads'),
            'upload_max_filesize' => iniBytes('upload_max_filesize'),
            'post_max_size' => iniBytes('post_max_size'),
        ],
    ]);
}

function uploadPackage(PDO $pdo, array $config): never {
    if (!extension_loaded('sodium')) {
        fail('PHP Sodium extension is required.', 500);
    }
    if (!isset($_POST['manifest']) || !is_string($_POST['manifest'])) {
        fail('Missing manifest form field.');
    }

    try {
        $manifestObject = json_decode(
            $_POST['manifest'], false, 64, JSON_THROW_ON_ERROR
        );
        $manifest = json_decode($_POST['manifest'], true, 64, JSON_THROW_ON_ERROR);
    } catch (JsonException $e) {
        fail('Manifest is not valid JSON.');
    }

    if (!is_array($manifest) || !($manifestObject instanceof stdClass)) {
        fail('Manifest must be a JSON object.');
    }
    foreach ([
        'format',
        'id',
        'name',
        'version',
        'board',
        'artifacts',
        'release_signature',
    ] as $field) {
        if (!array_key_exists($field, $manifest)) fail("Manifest is missing '$field'.");
    }

    if ($manifest['format'] !== 1) fail('Unsupported manifest format.');
    if (!is_string($manifest['id']) || !validateId($manifest['id'])) fail('Invalid application ID.');
    if (!is_string($manifest['name']) || trim($manifest['name']) === '' || strlen($manifest['name']) > 160) fail('Invalid application name.');
    if (!is_string($manifest['version']) || trim($manifest['version']) === '' || strlen($manifest['version']) > 64) fail('Invalid application version.');
    if (!is_string($manifest['board']) || trim($manifest['board']) === '' || strlen($manifest['board']) > 100) fail('Invalid board name.');
    if (!is_array($manifest['artifacts']) || !isset($manifest['artifacts']['firmware']) || !is_array($manifest['artifacts']['firmware'])) {
        fail('Manifest must contain an artifacts.firmware object.');
    }

    if (!is_string($manifest['release_signature'])) {
        fail('Release manifest signature is invalid.');
    }
    $releaseSignature = base64_decode($manifest['release_signature'], true);
    if ($releaseSignature === false ||
        strlen($releaseSignature) !== SODIUM_CRYPTO_SIGN_BYTES) {
        fail('Release manifest signature is invalid Base64 or has the wrong length.');
    }
    try {
        $publicKey = loadRawEd25519PublicKey((string)$config['public_key_file']);
        $releaseMessage = releaseSigningMessage($manifestObject);
    } catch (Throwable $e) {
        fail('Could not prepare release signature verification: ' . $e->getMessage(), 500);
    }
    $releaseDigest = hash('sha256', $releaseMessage, true);
    if (!sodium_crypto_sign_verify_detached(
        $releaseSignature,
        $releaseDigest,
        $publicKey
    )) {
        fail('Release manifest signature verification failed.', 403);
    }

    $artifactDefs = $manifest['artifacts'];
    if (count($artifactDefs) < 1 || count($artifactDefs) > MAX_ARTIFACTS) fail('Invalid artifact count.');

    $maxBytes = (int)($config['max_artifact_bytes'] ?? 33554432);
    $prepared = [];
    $firmwareDigest = null;
    $firmwareSignature = null;

    foreach ($artifactDefs as $key => $definition) {
        if (!is_string($key) || !preg_match('/^[A-Za-z0-9_-]{1,64}$/', $key)) {
            fail('Invalid artifact key.');
        }
        if (!is_array($definition)) fail("Artifact '$key' must be an object.");
        if (!isset($definition['file'], $definition['size'], $definition['sha256'])) {
            fail("Artifact '$key' is missing file, size, or sha256.");
        }
        if (!is_string($definition['file']) || $definition['file'] === '' || strlen($definition['file']) > 255) {
            fail("Invalid filename for artifact '$key'.");
        }
        if (!is_int($definition['size']) || $definition['size'] < 1 || $definition['size'] > $maxBytes) {
            fail("Invalid size for artifact '$key'.");
        }
        if (!validateSha256($definition['sha256'])) fail("Invalid SHA256 for artifact '$key'.");

        $field = 'artifact_' . $key;
        if (!isset($_FILES[$field]) || !is_array($_FILES[$field])) {
            if ($key === 'firmware') fail("Missing upload field '$field'.");
            $storedId = findStoredArtifact($pdo, $definition['sha256'], $definition['size']);
            if ($storedId === null) {
                fail("Missing upload field '$field', and the server does not have this file.");
            }
            $prepared[$key] = [
                'original_name' => basename($definition['file']),
                'stored_id' => $storedId,
            ];
            continue;
        }
        $file = $_FILES[$field];
        if (($file['error'] ?? UPLOAD_ERR_NO_FILE) !== UPLOAD_ERR_OK) {
            fail("Upload failed for artifact '$key'.");
        }
        if (!is_uploaded_file($file['tmp_name'])) fail("Invalid uploaded file for '$key'.");
        $actualSize = (int)$file['size'];
        if ($actualSize !== $definition['size'] || $actualSize > $maxBytes) {
            fail("Size mismatch for artifact '$key'.");
        }

        $digest = hash_file('sha256', $file['tmp_name'], true);
        if ($digest === false) fail("Could not hash artifact '$key'.");
        $digestHex = bin2hex($digest);
        if (!hash_equals(strtolower($definition['sha256']), $digestHex)) {
            fail("SHA256 mismatch for artifact '$key'.");
        }

        $signatureText = null;
        if ($key === 'firmware') {
            if (!isset($definition['signature']) || !is_string($definition['signature'])) {
                fail('Firmware signature is missing.');
            }
            $signature = base64_decode($definition['signature'], true);
            if ($signature === false || strlen($signature) !== SODIUM_CRYPTO_SIGN_BYTES) {
                fail('Firmware signature is invalid Base64 or has the wrong length.');
            }

            if (!sodium_crypto_sign_verify_detached($signature, $digest, $publicKey)) {
                fail('Firmware signature verification failed.', 403);
            }
            $signatureText = base64_encode($signature);
            $firmwareDigest = $digestHex;
            $firmwareSignature = $signatureText;
        }

        $mime = 'application/octet-stream';
        if (function_exists('finfo_open')) {
            $finfo = finfo_open(FILEINFO_MIME_TYPE);
            if ($finfo) {
                $detected = finfo_file($finfo, $file['tmp_name']);
                if (is_string($detected) && $detected !== '') $mime = $detected;
                finfo_close($finfo);
            }
        }

        $content = file_get_contents($file['tmp_name']);
        if ($content === false) fail("Could not read artifact '$key'.");

        $prepared[$key] = [
            'original_name' => basename((string)$definition['file']),
            'mime_type' => $mime,
            'byte_size' => $actualSize,
            'sha256' => $digestHex,
            'signature' => $signatureText,
            'content' => $content,
        ];
    }

    // The release signature authenticates the manifest; the firmware signature authenticates its bytes.
    $releaseDate = null;
    if (isset($manifest['release_date']) && is_string($manifest['release_date'])) {
        $releaseDate = $manifest['release_date'];
    }

    $manifestJson = json_encode($manifest, JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE);
    if ($manifestJson === false) fail('Could not encode manifest.');

    try {
        $pdo->beginTransaction();

        $stmt = $pdo->prepare(
            'INSERT INTO cyd_apps (app_key, name, board)
             VALUES (?, ?, ?)
             ON DUPLICATE KEY UPDATE name = VALUES(name), board = VALUES(board)'
        );
        $stmt->execute([$manifest['id'], $manifest['name'], $manifest['board']]);

        $stmt = $pdo->prepare('SELECT id FROM cyd_apps WHERE app_key = ? FOR UPDATE');
        $stmt->execute([$manifest['id']]);
        $appId = (int)$stmt->fetchColumn();

        $stmt = $pdo->prepare(
            'INSERT INTO cyd_releases (app_id, version, release_date, manifest_json)
             VALUES (?, ?, ?, ?)'
        );
        $stmt->execute([$appId, $manifest['version'], $releaseDate, $manifestJson]);
        $releaseId = (int)$pdo->lastInsertId();

        $stmt = $pdo->prepare(
            'INSERT INTO cyd_artifacts
             (release_id, artifact_key, original_name, mime_type, byte_size, sha256, signature, content)
             VALUES (?, ?, ?, ?, ?, ?, ?, ?)'
        );

        $copy = $pdo->prepare(
            'INSERT INTO cyd_artifacts
             (release_id, artifact_key, original_name, mime_type, byte_size, sha256, signature, content)
             SELECT ?, ?, ?, mime_type, byte_size, sha256, NULL, content
             FROM cyd_artifacts WHERE id = ?'
        );

        $reused = 0;
        foreach ($prepared as $key => $artifact) {
            if (isset($artifact['stored_id'])) {
                $copy->bindValue(1, $releaseId, PDO::PARAM_INT);
                $copy->bindValue(2, $key);
                $copy->bindValue(3, $artifact['original_name']);
                $copy->bindValue(4, $artifact['stored_id'], PDO::PARAM_INT);
                $copy->execute();
                if ($copy->rowCount() !== 1) {
                    throw new PDOException("Stored file for '$key' has disappeared.");
                }
                $reused++;
                continue;
            }
            $stmt->bindValue(1, $releaseId, PDO::PARAM_INT);
            $stmt->bindValue(2, $key);
            $stmt->bindValue(3, $artifact['original_name']);
            $stmt->bindValue(4, $artifact['mime_type']);
            $stmt->bindValue(5, $artifact['byte_size'], PDO::PARAM_INT);
            $stmt->bindValue(6, $artifact['sha256']);
            $stmt->bindValue(7, $artifact['signature']);
            $stmt->bindValue(8, $artifact['content'], PDO::PARAM_LOB);
            $stmt->execute();
        }

        $pdo->commit();
    } catch (PDOException $e) {
        if ($pdo->inTransaction()) $pdo->rollBack();
        if ($e->getCode() === '23000') {
            fail('This application version already exists. Re-upload rejected.', 409);
        }
        error_log('CYD upload database error: ' . $e->getMessage());
        fail('Database error while saving release.', 500);
    }

    jsonResponse([
        'ok' => true,
        'message' => 'Release accepted and stored.',
        'reused_artifacts' => $reused,
        'app_id' => $manifest['id'],
        'version' => $manifest['version'],
        'release_id' => $releaseId,
        'firmware_sha256' => $firmwareDigest,
        'firmware_signature' => $firmwareSignature,
    ], 201);
}

function catalogData(PDO $pdo): array {
    $sql = "
        SELECT a.app_key, a.name, a.board, r.id AS release_id,
               r.version, r.release_date, r.created_at
        FROM cyd_apps a
        JOIN cyd_releases r ON r.id = (
            SELECT r2.id FROM cyd_releases r2
            WHERE r2.app_id = a.id
            ORDER BY r2.created_at DESC, r2.id DESC
            LIMIT 1
        )
        ORDER BY a.name
    ";
    return $pdo->query($sql)->fetchAll();
}

// Which format App Update on a device expects, or null if a browser or program asks.
// 0: versions 1.0.0 to 1.0.2, 1: version 1.0.3, later versions send their number.
function updaterApi(): ?int {
    if (!str_starts_with((string)($_SERVER['HTTP_USER_AGENT'] ?? ''), 'ESP32HTTPClient')) {
        return null;
    }
    if (isset($_GET['api'])) return max(0, (int)$_GET['api']);
    return isset($_GET['compact']) ? 1 : 0;
}

// $limit: number of releases to return, newest first. Null returns all of them.
function appData(PDO $pdo, string $appKey, ?int $limit = null): ?array {
    $stmt = $pdo->prepare('SELECT * FROM cyd_apps WHERE app_key = ?');
    $stmt->execute([$appKey]);
    $app = $stmt->fetch();
    if (!$app) return null;

    $stmt = $pdo->prepare(
        'SELECT id, version, release_date, created_at, manifest_json
         FROM cyd_releases WHERE app_id = ? ORDER BY created_at DESC, id DESC' .
        ($limit === null ? '' : ' LIMIT ' . $limit)
    );
    $stmt->execute([$app['id']]);
    $releases = $stmt->fetchAll();

    foreach ($releases as &$release) {
        $q = $pdo->prepare(
            'SELECT id, artifact_key, original_name, mime_type, byte_size, sha256, signature
             FROM cyd_artifacts WHERE release_id = ? ORDER BY artifact_key'
        );
        $q->execute([$release['id']]);
        $release['artifacts'] = $q->fetchAll();
    }
    unset($release);

    return ['app' => $app, 'releases' => $releases];
}

try {
    $pdo = db($config);
} catch (Throwable $e) {
    error_log('CYD database connection error: ' . $e->getMessage());
    http_response_code(500);
    exit('Database connection failed. Check server configuration.');
}

$action = $_GET['action'] ?? '';
if ($action === 'upload') {
    if ($_SERVER['REQUEST_METHOD'] !== 'POST') fail('POST required.', 405);
    uploadPackage($pdo, $config);
}

if ($action === 'stored') {
    if ($_SERVER['REQUEST_METHOD'] !== 'POST') fail('POST required.', 405);
    storedArtifacts($pdo);
}

if ($action === 'catalog') {
    $applications = catalogData($pdo);
    // 1.0.4 and earlier do not send their number here. For them, action=app decides.
    if (isset($_GET['api']) && (updaterApi() ?? MIN_UPDATER_API) < MIN_UPDATER_API) {
        $applications = array_values(array_filter(
            $applications, fn(array $app): bool => $app['app_key'] === UPDATER_APP_KEY
        ));
    }
    jsonResponse(['ok' => true, 'applications' => $applications]);
}

if ($action === 'app') {
    $key = (string)($_GET['id'] ?? '');
    if (!validateId($key)) fail('Invalid application ID.');
    $limit = null;
    if (isset($_GET['limit'])) {
        $limit = filter_input(INPUT_GET, 'limit', FILTER_VALIDATE_INT);
        if (!$limit || $limit < 1) fail('Invalid limit.');
    }
    $api = updaterApi();
    if ($api !== null && $api < MIN_UPDATER_API) {
        // These versions load the files of all apps at once and can run out of memory.
        if ($key !== UPDATER_APP_KEY) jsonResponse(['ok' => true, 'releases' => []], 200, true);
        $limit = 1;
    }
    $data = appData($pdo, $key, $limit);
    if (!$data) fail('Application not found.', 404);
    if (isset($_GET['compact'])) {
        // App Update has little memory. The rest is in the manifest as well.
        foreach ($data['releases'] as &$release) {
            $release = [
                'version' => $release['version'],
                'manifest_json' => $release['manifest_json'],
                'artifacts' => array_map(fn(array $artifact): array => [
                    'id' => $artifact['id'],
                    'artifact_key' => $artifact['artifact_key'],
                ], $release['artifacts']),
            ];
        }
        unset($release);
        jsonResponse(['ok' => true, 'releases' => $data['releases']], 200, true);
    }
    jsonResponse(['ok' => true] + $data, 200, $api !== null);
}

if ($action === 'manifest') {
    $releaseId = filter_input(INPUT_GET, 'release_id', FILTER_VALIDATE_INT);
    if (!$releaseId || $releaseId < 1) fail('Invalid release ID.');
    $stmt = $pdo->prepare('SELECT manifest_json FROM cyd_releases WHERE id = ?');
    $stmt->execute([$releaseId]);
    $manifest = $stmt->fetchColumn();
    if ($manifest === false) fail('Release not found.', 404);
    header('Content-Type: application/json; charset=utf-8');
    header('Content-Disposition: inline; filename="release-manifest.json"');
    echo $manifest;
    exit;
}

if ($action === 'download') {
    $artifactId = filter_input(INPUT_GET, 'artifact_id', FILTER_VALIDATE_INT);
    if (!$artifactId || $artifactId < 1) fail('Invalid artifact ID.');
    $stmt = $pdo->prepare(
        'SELECT original_name, mime_type, byte_size, content
         FROM cyd_artifacts WHERE id = ?'
    );
    $stmt->execute([$artifactId]);
    $artifact = $stmt->fetch();
    if (!$artifact) fail('Artifact not found.', 404);

    header('Content-Type: ' . $artifact['mime_type']);
    header('Content-Length: ' . $artifact['byte_size']);
    header('Content-Disposition: attachment; filename="' .
        str_replace(['"', "\r", "\n"], '', $artifact['original_name']) . '"');
    header('X-Content-Type-Options: nosniff');
    header('Cache-Control: public, max-age=86400');
    echo $artifact['content'];
    exit;
}

// Default HTML catalog, or HTML details page with ?app=<id>.
$appKey = (string)($_GET['app'] ?? '');
?><!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>CYD Application Repository</title>
<style>
body{font:16px/1.5 system-ui,sans-serif;max-width:1050px;margin:2rem auto;padding:0 1rem;color:#20242a}
h1,h2,h3{line-height:1.2}a{color:#075db5}table{width:100%;border-collapse:collapse;margin:1rem 0}
th,td{text-align:left;padding:.65rem;border-bottom:1px solid #ddd;vertical-align:top}
th{background:#f3f5f7}.muted{color:#626b75;font-size:.9rem}.hash{font:12px/1.4 ui-monospace,monospace;overflow-wrap:anywhere}
.card{border:1px solid #ddd;border-radius:8px;padding:1rem;margin:1rem 0;overflow-wrap:anywhere}
.back{display:inline-block;margin-bottom:1rem}
code{background:#f1f3f5;padding:.1rem .25rem;border-radius:3px}
@media(max-width:650px){table{font-size:13px}th,td{padding:.4rem}}
</style>
</head>
<body>
<h1><a href="index.php" style="text-decoration:none;color:inherit">CYD Application Repository</a></h1>
<?php if ($appKey !== ''):
    if (!validateId($appKey)):
        http_response_code(400); ?>
        <p>Invalid application ID.</p>
    <?php else:
        $data = appData($pdo, $appKey);
        if (!$data): http_response_code(404); ?>
            <p>Application not found.</p>
        <?php else: ?>
            <a class="back" href="index.php">&larr; All applications</a>
            <h2><?= h($data['app']['name']) ?></h2>
            <p class="muted">ID: <?= h($data['app']['app_key']) ?> · Board: <?= h($data['app']['board']) ?></p>
            <?php foreach ($data['releases'] as $release): ?>
                <section class="card">
                    <h3>Version <?= h($release['version']) ?></h3>
                    <p class="muted">Release date: <?= h($release['release_date'] ?? 'Not supplied') ?> · Uploaded: <?= h($release['created_at']) ?></p>
                    <p><a href="index.php?action=manifest&amp;release_id=<?= (int)$release['id'] ?>">Download JSON manifest</a></p>
                    <table>
                    <thead><tr><th>Component</th><th>Size</th><th>SHA256</th><th>Signature</th><th>Download</th></tr></thead>
                    <tbody>
                    <?php foreach ($release['artifacts'] as $artifact): ?>
                        <tr>
                            <td><?= h($artifact['artifact_key']) ?><br><span class="muted"><?= h($artifact['original_name']) ?></span></td>
                            <td><?= number_format((int)$artifact['byte_size']) ?> bytes</td>
                            <td class="hash"><?= h($artifact['sha256']) ?></td>
                            <td class="hash"><?= $artifact['signature'] ? h($artifact['signature']) : '<span class="muted">Not signed</span>' ?></td>
                            <td><a href="index.php?action=download&amp;artifact_id=<?= (int)$artifact['id'] ?>">Download</a></td>
                        </tr>
                    <?php endforeach; ?>
                    </tbody></table>
                </section>
            <?php endforeach; ?>
        <?php endif; ?>
    <?php endif; ?>
<?php else: ?>
    <p>Available ESP32-CYD applications and their latest published releases.</p>
    <table>
    <thead><tr><th>Application</th><th>ID</th><th>Board</th><th>Latest version</th><th>Release date</th><th>Details</th></tr></thead>
    <tbody>
    <?php foreach (catalogData($pdo) as $app): ?>
        <tr>
            <td><?= h($app['name']) ?></td>
            <td><code><?= h($app['app_key']) ?></code></td>
            <td><?= h($app['board']) ?></td>
            <td><?= h($app['version']) ?></td>
            <td><?= h($app['release_date'] ?? '—') ?></td>
            <td><a href="index.php?app=<?= rawurlencode($app['app_key']) ?>">View release</a></td>
        </tr>
    <?php endforeach; ?>
    </tbody></table>
    <?php if (!catalogData($pdo)): ?><p>No applications have been published yet.</p><?php endif; ?>
<?php endif; ?>
</body></html>
