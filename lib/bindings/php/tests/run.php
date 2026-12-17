<?php

declare(strict_types=1);

use KVLite\Exception\NotFoundException;
use KVLite\HttpDatabase;
use KVLite\KVLite;
use KVLite\Native\LibraryFinder;

$package = dirname(__DIR__);
spl_autoload_register(static function (string $class) use ($package): void {
    $prefix = 'KVLite\\';
    if (!str_starts_with($class, $prefix)) {
        return;
    }
    $path = $package.'/src/'.str_replace('\\', '/', substr($class, strlen($prefix))).'.php';
    if (is_file($path)) {
        require $path;
    }
});

function check(bool $condition, string $message): void
{
    if (!$condition) {
        throw new RuntimeException($message);
    }
}

$library = $argv[1] ?? '';
check($library !== '', 'mock library path is required');
// The mock accepts any driver name; a real host library accepts the drivers
// it registers, so CI selects it with KVLITE_PHP_TEST_DRIVER.
$driver = getenv('KVLITE_PHP_TEST_DRIVER') ?: 'leveldb';

$catalog = sys_get_temp_dir().'/kvlite-php-catalog-'.bin2hex(random_bytes(6));
$installed = $catalog.'/drivers/leveldb/lib/'.basename($library);
check(mkdir(dirname($installed), 0700, true), 'cannot create test catalog');
check(copy($library, $installed), 'cannot copy test library');
$host = $catalog.'/lib/'.basename($library);
check(mkdir(dirname($host), 0700, true), 'cannot create host catalog');
check(copy($library, $host), 'cannot copy host library');
$previousCatalog = getenv('KVLITE_SYSTEM_MODULE_PATH');
$previousLibrary = getenv('KVLITE_LIBRARY_PATH');
$previousHome = getenv('KVLITE_HOME');
putenv('KVLITE_SYSTEM_MODULE_PATH='.$catalog);
putenv('KVLITE_LIBRARY_PATH');
putenv('KVLITE_HOME');
$preferHost = !(PHP_OS_FAMILY === 'Darwin' && in_array(strtolower(php_uname('m')), ['x86_64', 'amd64'], true));
check(LibraryFinder::find(driver: 'leveldb') === ($preferHost ? $host : $installed), 'installed catalog selected the wrong library');
$previousCatalog === false ? putenv('KVLITE_SYSTEM_MODULE_PATH') : putenv('KVLITE_SYSTEM_MODULE_PATH='.$previousCatalog);
$previousLibrary === false ? putenv('KVLITE_LIBRARY_PATH') : putenv('KVLITE_LIBRARY_PATH='.$previousLibrary);
$previousHome === false ? putenv('KVLITE_HOME') : putenv('KVLITE_HOME='.$previousHome);
unlink($installed);
unlink($host);
rmdir(dirname($host));
rmdir(dirname($installed));
rmdir(dirname(dirname($installed)));
rmdir(dirname(dirname(dirname($installed))));
rmdir($catalog);

$database = KVLite::open('/tmp/kvlite-php-mock', $library, driver: $driver);
$database->put('user:101', ['id' => 101, 'name' => 'Ada'], 60);
check($database->get('user:101') === ['id' => 101, 'name' => 'Ada'], 'native JSON round trip failed');
$database->putBytes("binary\0key", "value\0bytes");
check($database->getBytes("binary\0key") === "value\0bytes", 'native binary round trip failed');
$database->delete("binary\0key");
try {
    $database->getBytes("binary\0key");
    throw new RuntimeException('missing key did not throw');
} catch (NotFoundException) {
}
$database->close();

// `backend` remains an embedded-call compatibility alias.
KVLite::open('/tmp/kvlite-php-legacy-backend', $library, $driver)->close();

$requests = [];
$remote = new HttpDatabase('http://127.0.0.1:8089', 'secret', 5, static function (string $method, string $url, ?string $body, array $headers) use (&$requests): array {
    $requests[] = [$method, $url, $body, $headers];
    return match ($method) {
        'PUT', 'DELETE' => [204, ''],
        'GET' => [200, '{"enabled":true}'],
    };
}, 'leveldb');
$remote->put('flags:101', ['enabled' => true], 30);
check($remote->get('flags:101') === ['enabled' => true], 'HTTP JSON round trip failed');
$remote->delete('flags:101');
check(count($requests) === 3, 'HTTP request count mismatch');
check(str_contains($requests[0][1], 'ttl_seconds=30'), 'HTTP TTL was not sent');
check(in_array('Authorization: Bearer secret', $requests[0][3], true), 'HTTP token was not sent');
check(in_array('X-KVLite-Driver: leveldb', $requests[0][3], true), 'HTTP driver was not sent');

fwrite(STDOUT, "PHP binding tests passed\n");
