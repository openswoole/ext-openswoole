--TEST--
openswoole_http_server: cookie with partitioned
--SKIPIF--
<?php require __DIR__ . '/../include/skipif.inc'; ?>
--FILE--
<?php declare(strict_types = 1);
require __DIR__ . '/../include/bootstrap.php';

$pm = new SwooleTest\ProcessManager;
$pm->parentFunc = function () use ($pm) {
    co::run(function () use ($pm) {
        $cli = new OpenSwoole\Coroutine\Http\Client('127.0.0.1', $pm->getFreePort());
        Assert::true($cli->get('/'));
        foreach ($cli->set_cookie_headers as $header) {
            echo preg_replace('/expires=[^;]+/', 'expires=DATE', $header), "\n";
        }
    });
    $pm->kill();
};
$pm->childFunc = function () use ($pm) {
    $http = new OpenSwoole\Http\Server('127.0.0.1', $pm->getFreePort(), SWOOLE_BASE);
    $http->set(['log_file' => '/dev/null']);
    $http->on('workerStart', function () use ($pm) {
        $pm->wakeup();
    });
    $http->on('request', function ($request, $response) {
        $response->cookie('a', '1', 0, '/', '', true, true, 'None', '', true);
        $response->cookie('b', '2', 0, '/', '', true, true, 'None', '', false);
        $response->cookie('c', '3', 0, '/', '', true, true, 'None');
        $response->rawcookie('d', '4', 0, '/', '', true, false, 'None', 'High', true);
        $response->cookie('e', '', 0, '/', '', true, true, 'None', '', true);
        $response->cookie('f', '6', 253402300799, '/', 'example.com', true, true, 'None', 'Medium', true);
        $response->end();
    });
    $http->start();
};
$pm->childFirst();
$pm->run();
?>
--EXPECTREGEX--
a=1; path=\/; secure; httponly; samesite=None; partitioned
b=2; path=\/; secure; httponly; samesite=None
c=3; path=\/; secure; httponly; samesite=None
d=4; path=\/; secure; samesite=None; priority=High; partitioned
e=deleted; expires=DATE; Max-Age=0; path=\/; secure; httponly; samesite=None; partitioned
f=6; expires=DATE; Max-Age=\d+; path=\/; domain=example\.com; secure; httponly; samesite=None; priority=Medium; partitioned
