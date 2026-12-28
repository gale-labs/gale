#!/usr/bin/env python3
"""Bounded CLI regression checks with isolated config/state and ephemeral ports."""
import argparse
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--binary', required=True, type=Path)
    args = parser.parse_args()
    binary = args.binary.resolve()
    with tempfile.TemporaryDirectory(prefix='gale-cli-smoke-') as temporary:
        root = Path(temporary)
        config = root / 'fresh' / 'config.json'
        env = os.environ.copy() | {'GALE_CONFIG': str(config),
            'GALE_STATE_DIR': str(root / 'state'), 'GALE_LANG': 'en',
            'GALE_PLUGIN_INDEX_URL': 'http://127.0.0.1:1/index.json',
            'GALE_PLUGIN_TAGGED_URL': 'http://127.0.0.1:1/tagged.json'}
        for key in ['GALE_PROXY', 'HTTPS_PROXY', 'https_proxy',
                    'HTTP_PROXY', 'http_proxy', 'NO_PROXY', 'no_proxy']:
            env.pop(key, None)

        def run(*arguments, input=None, code=0):
            # Literal bytes keep CRLF literal on Windows too; text-mode pipes
            # would translate the test's \r\n into \r\r\n before the CLI sees it.
            reply = subprocess.run([str(binary), *arguments], env=env,
                                   input=input.encode('utf-8') if input is not None else None,
                                   capture_output=True, timeout=20)
            assert reply.returncode == code, (arguments, reply.returncode, reply.stderr.decode('utf-8'))
            return reply.stdout.decode('utf-8')

        print('version:', run('--version').strip())
        run('serve', '--check', '--port', '0')
        run('serve', '--print-config', '--port', '0')
        assert not config.exists(), 'read-only serve checks wrote a config'
        process = None
        with (root / 'serve.log').open('wb') as log:
            try:
                process = subprocess.Popen([str(binary), 'serve', '--port', '0', '--quiet', '--no-persist'],
                                           env=env, stdout=log, stderr=log)
                port = None
                for _ in range(120):
                    assert process.poll() is None, (root / 'serve.log').read_text(encoding='utf-8')
                    records = list((root / 'state').glob('gale-*.pid'))
                    if records:
                        port = json.loads(records[0].read_text(encoding='utf-8'))['port']
                        break
                    time.sleep(0.05)
                assert port and port != 8787, 'ephemeral listener never started'
                assert config.is_file(), 'first serve did not create its configuration'
                seed = json.loads(config.read_text(encoding='utf-8'))
                assert seed['server']['port'] == 8787, 'one-off CLI override was persisted'
                # Save port 0 in this isolated file to exercise management discovery.
                seed['server']['port'] = 0
                config.write_text(json.dumps(seed), encoding='utf-8')
                snapshot = json.loads(run('status', '--json'))
                assert snapshot['reachable'] and snapshot['port'] == port, snapshot
                assert snapshot['config_writable'], 'new configuration is incorrectly read-only'
                run('logs', '--json')
                run('explain', 'gpt-4o', '--json')
                before = hashlib.sha256(config.read_bytes()).hexdigest()
                parsed = json.loads(run('config', 'load', '-', '--dry-run', '--json',
                    input='{"schema":3,"providers":[],"routes":[]}'))
                assert parsed['ok'] and hashlib.sha256(config.read_bytes()).hexdigest() == before
                run('providers', 'add', 'stdin-check', '--base-url', 'http://127.0.0.1:9',
                    '--key-stdin', input='fake-only-key\r\n')
                providers = json.loads(config.read_text(encoding='utf-8'))['providers']
                assert next(item['api_key'] for item in providers if item['id'] == 'stdin-check') == 'fake-only-key'
                example = Path(__file__).resolve().parents[1] / 'examples' / 'plugins' / 'example-provider'
                market = json.loads(run('--json', 'plugin', 'market'))
                assert market['offline'] and market['entries'] == [], market
                run('plugin', 'add', str(example))
                run('--json', 'plugin', 'reload')
                installed = json.loads(run('--json', 'plugin', 'on', 'example-provider'))
                assert installed['supported'], installed
                plugin = next(item for item in installed['plugins'] if item['id'] == 'example-provider')
                assert not plugin['error'] and plugin['providers'][0]['key'] == 'example-provider/demo', plugin
                run('providers', 'add', 'preset-check', '--from-plugin', 'example-provider/demo',
                    '--base-url', 'http://127.0.0.1:9', '--key-env', 'EXAMPLE_TEST_KEY')
                providers = json.loads(config.read_text(encoding='utf-8'))['providers']
                preset = next(item for item in providers if item['id'] == 'preset-check')
                assert preset['protocol'] == 'plugin:js-example-provider' and preset['models'] == ['demo'], preset
                assert preset['base_url'] == 'http://127.0.0.1:9' and preset['api_key'] == '${EXAMPLE_TEST_KEY}', preset
                run('providers', 'add', 'missing-preset', '--from-plugin', 'example-provider/missing', code=3)
                removed = json.loads(run('--json', 'plugin', 'remove', 'example-provider'))
                assert not removed['cleanup_pending'] and not any(item['id'] == 'example-provider' for item in removed['plugins']), removed
                assert not (config.parent / 'plugins' / 'example-provider').exists()
                connection = http.client.HTTPConnection('127.0.0.1', port, timeout=5)
                connection.request('POST', '/__gale/shutdown')
                response = connection.getresponse()
                assert response.status == 200
                response.read()
                connection.close()
                assert process.wait(timeout=10) == 0
                run('status', '--json', code=4)
                # A corrupt file is never overwritten by startup.
                config.write_text('{broken')
                run('serve', '--port', '0', code=3)
                assert config.read_text() == '{broken'

                # `bench` must warn to stderr in JSON mode, average latency over succeeded runs only,
                # ignore fast HTTP errors in minimum latency, and exit non-zero when all runs fail.
                calls = {'n': 0}

                class BenchHandler(BaseHTTPRequestHandler):
                    def do_POST(self):
                        length = int(self.headers.get('Content-Length') or 0)
                        _ = self.rfile.read(length) if length else b''
                        calls['n'] += 1
                        idx = calls['n']
                        if idx in (1, 3):
                            self.send_response(500)
                            self.send_header('Content-Type', 'application/json')
                            self.end_headers()
                            self.wfile.write(b'{"error":"upstream failed"}')
                        else:
                            time.sleep(0.03)
                            self.send_response(200)
                            self.send_header('Content-Type', 'application/json')
                            self.end_headers()
                            self.wfile.write(b'{"choices":[{"message":{"content":"ok"}}],"usage":{"prompt_tokens":3,"completion_tokens":1}}')

                    def log_message(self, *a):
                        pass

                bench_srv = HTTPServer(('127.0.0.1', 0), BenchHandler)
                threading.Thread(target=bench_srv.serve_forever, daemon=True).start()
                try:
                    bench_cfg = root / 'bench.json'
                    bench_cfg.write_text(json.dumps({
                        'schema': 3,
                        'providers': [{
                            'id': 'flaky',
                            'base_url': f'http://127.0.0.1:{bench_srv.server_port}/v1',
                            'models': ['m'],
                        }],
                        'routes': [],
                    }), encoding='utf-8')
                    bench_reply = subprocess.run(
                        [str(binary), '--config', str(bench_cfg), '--json', 'bench', '--model', 'm', '--runs', '4'],
                        env=env, capture_output=True, text=True, timeout=20,
                    )
                    assert bench_reply.returncode == 0, (bench_reply.returncode, bench_reply.stderr, bench_reply.stdout)
                    assert 'costs money' in bench_reply.stderr, bench_reply.stderr
                    bench_doc = json.loads(bench_reply.stdout)
                    row = bench_doc['results'][0]
                    assert row['runs'] == 4 and row['succeeded'] == 2 and row['failures'] == 2, row
                    assert row['latency_ms_min'] >= 20.0 and row['latency_ms_avg'] >= 20.0, row

                    fail_cfg = root / 'bench_fail.json'
                    fail_cfg.write_text(json.dumps({
                        'schema': 3,
                        'providers': [{
                            'id': 'dead',
                            'base_url': 'http://127.0.0.1:1/v1',
                            'models': ['m'],
                        }],
                        'routes': [],
                    }), encoding='utf-8')
                    fail_reply = subprocess.run(
                        [str(binary), '--config', str(fail_cfg), '--json', 'bench', '--model', 'm', '--runs', '1'],
                        env=env, capture_output=True, text=True, timeout=20,
                    )
                    assert fail_reply.returncode == 1, (fail_reply.returncode, fail_reply.stdout, fail_reply.stderr)
                finally:
                    bench_srv.shutdown()

                print('CLI first-run, dynamic-port, provider presets, bench accuracy, key preservation and shutdown: PASS')
            finally:
                if process is not None and process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=5)


if __name__ == '__main__':
    main()
