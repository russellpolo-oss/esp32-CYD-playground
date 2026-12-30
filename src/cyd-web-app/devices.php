<?php
declare(strict_types=1);

/*
 * Lists the devices that have contacted the website, and approves them. Only approved
 * devices can store and receive data, see README.md, section 7.
 *
 * Run it on the server:
 *   php devices.php                  List, then ask what to change
 *   php devices.php list
 *   php devices.php trust <device>   <device> is the number in the list or the MAC address
 *   php devices.php untrust <device>
 */
if (PHP_SAPI !== 'cli') {
    http_response_code(404);
    exit;
}

function stop(string $message): never {
    fwrite(STDERR, $message . PHP_EOL);
    exit(1);
}

function readDevices(PDO $pdo): array {
    return $pdo->query(
        'SELECT id, family_code, device_id, trusted, first_seen, last_seen
         FROM cyd_devices ORDER BY family_code, last_seen DESC, id DESC'
    )->fetchAll();
}

function macAddress(string $deviceId): string {
    return implode(':', str_split($deviceId, 2));
}

function printDevices(array $devices): void {
    if (!$devices) {
        echo "No devices yet. Run App Update on a device first.\n";
        return;
    }
    $format = "%5s  %-17s  %-10s  %-8s  %-19s  %-19s\n";
    printf($format, 'No.', 'MAC address', 'Family', 'Trusted', 'First seen', 'Last seen');
    foreach ($devices as $device) {
        printf($format, $device['id'], macAddress($device['device_id']),
            $device['family_code'], $device['trusted'] ? 'yes' : 'no',
            $device['first_seen'], $device['last_seen']);
    }
    $counts = array_count_values(array_column($devices, 'device_id'));
    if ($counts && max($counts) > 1) {
        echo "\nA MAC address that is listed twice has a new key: its storage was erased, or\n",
            "another device is pretending to be it. Trust the new one only if you know why.\n";
    }
}

// Finds a device by its number or MAC address. Prints why if that is not possible.
function findDevice(array $devices, string $text): ?array {
    $mac = strtoupper(str_replace([':', '-'], '', $text));
    $isMac = (bool)preg_match('/^[0-9A-F]{12}$/D', $mac);
    $found = array_values(array_filter($devices, fn(array $device): bool => $isMac
        ? $device['device_id'] === $mac
        : (string)$device['id'] === $text));
    if (count($found) === 1) return $found[0];
    echo $found ? "This MAC address is listed more than once, use the number.\n"
        : "Device '$text' is not in the list.\n";
    return null;
}

function setTrusted(PDO $pdo, array $device, bool $trusted): void {
    $stmt = $pdo->prepare('UPDATE cyd_devices SET trusted = ? WHERE id = ?');
    $stmt->execute([(int)$trusted, $device['id']]);
    echo macAddress($device['device_id']), $trusted
        ? " is trusted now. Run App Update on it again to share the data.\n"
        : " is not trusted any more. It keeps the passwords that it has already.\n";
}

$configFile = getenv('CYD_CONFIG_FILE') ?: (__DIR__ . '/config.php');
if (!is_file($configFile)) stop('Server configuration is missing: ' . $configFile);
$config = require $configFile;
try {
    $pdo = new PDO($config['db_dsn'], $config['db_user'], $config['db_pass'], [
        PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION,
        PDO::ATTR_DEFAULT_FETCH_MODE => PDO::FETCH_ASSOC,
        PDO::ATTR_EMULATE_PREPARES => false,
    ]);
} catch (PDOException $e) {
    stop('Database connection failed: ' . $e->getMessage());
}
try {
    $devices = readDevices($pdo);
} catch (PDOException $e) {
    stop("Cannot read the table cyd_devices. It is created when the first device runs\n" .
        'App Update with the new index.php. (' . $e->getMessage() . ')');
}

$command = $argv[1] ?? '';
if ($command === 'list' && $argc === 2) {
    printDevices($devices);
    exit(0);
}
if (($command === 'trust' || $command === 'untrust') && $argc === 3) {
    $device = findDevice($devices, $argv[2]);
    if ($device === null) exit(1);
    setTrusted($pdo, $device, $command === 'trust');
    exit(0);
}
if ($argc > 1) {
    stop('Usage: php devices.php [list | trust <device> | untrust <device>]');
}

while (true) {
    $devices = readDevices($pdo);
    echo "\n";
    printDevices($devices);
    if (!$devices) exit(0);
    echo "\nNumber of the device to change, or Enter to quit: ";
    $input = fgets(STDIN);
    $input = $input === false ? '' : trim($input);
    if ($input === '') exit(0);
    $device = findDevice($devices, $input);
    if ($device === null) continue;
    echo $device['trusted'] ? 'Remove the trust from ' : 'Trust ',
        macAddress($device['device_id']), '? [y/N] ';
    if (strtolower(trim((string)fgets(STDIN))) === 'y') {
        setTrusted($pdo, $device, !$device['trusted']);
    }
}
