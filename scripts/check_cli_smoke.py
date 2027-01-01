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
import sys
import tempfile
import threading
import time


def check_interactive_pty(binary, config, state, env, timeout=20.0):
    """Linux pty first-run key prompt: no echo, saved, port override not saved."""
    import pty
    import select
    import termios

    key = 'fake-pty-only-key-9f3a2c'
    deadline = time.monotonic() + timeout
    master, slave = pty.openpty()
    process = None
    output = bytearray()

    def drain(wait):
        ready, _, _ = select.select([master], [], [], wait)
        if not ready:
            return
        try:
            chunk = os.read(master, 4096)
        except OSError:
            return
        if chunk:
            output.extend(chunk)

    def text():
        return output.decode('utf-8', 'replace')

    def wait_for(predicate, what):
        while time.monotonic() < deadline:
            drain(0.05)
            if predicate():
                return
            assert process.poll() is None, (what, text())
        raise AssertionError(f'timed out waiting for {what}: {text()}')

    try:
        process = subprocess.Popen(
            [str(binary), 'serve', '--port', '0', '--no-persist'],
            stdin=slave, stdout=slave, stderr=slave, env=env, start_new_session=True)

        def echo_disabled():
            try:
                return not (termios.tcgetattr(slave)[3] & termios.ECHO)
            except termios.error:
                return False

        wait_for(echo_disabled, 'slave termios ECHO to be disabled')
        os.write(master, key.encode('utf-8') + b'\n')
        wait_for(lambda: bool(list(state.glob('gale-*.pid'))), 'ephemeral listener')
        drain(0.05)

        assert key not in text(), f'key was echoed on the pty: {text()}'
        seed = json.loads(config.read_text(encoding='utf-8'))
        assert seed['server']['api_key'] == key, seed['server']['api_key']
        assert seed['server']['port'] == 8787, 'one-off --port override was persisted'
        port = json.loads(next(state.glob('gale-*.pid')).read_text(encoding='utf-8'))['port']
        assert port and port != 8787, port

        def request(path, headers):
            connection = http.client.HTTPConnection('127.0.0.1', port, timeout=5)
            try:
                connection.request('GET', path, headers=headers)
                response = connection.getresponse()
                return response.status, response.read()
            finally:
                connection.close()

        status, _ = request('/v1/models', {})
        assert status == 401, status
        status, body = request('/v1/models', {'Authorization': f'Bearer {key}'})
        assert status == 200, (status, body)

        connection = http.client.HTTPConnection('127.0.0.1', port, timeout=5)
        try:
            connection.request('POST', '/__gale/shutdown',
                               headers={'Authorization': f'Bearer {key}'})
            response = connection.getresponse()
            assert response.status == 200, response.status
            response.read()
        finally:
            connection.close()
        assert process.wait(timeout=10) == 0
    finally:
        if process is not None and process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
        os.close(master)
        os.close(slave)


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

                if sys.platform == 'linux':
                    interactive_config = root / 'interactive' / 'config.json'
                    interactive_state = root / 'interactive-state'
                    check_interactive_pty(binary, interactive_config, interactive_state,
                        env | {'GALE_CONFIG': str(interactive_config),
                               'GALE_STATE_DIR': str(interactive_state)})
                    print('interactive pty key prompt, no echo, 401/200: PASS')

                # `bench` must warn to stderr in JSON mode, validate completion bodies,
                # reject 200 HTML/invalid responses with fabricated usage, price via routed
                # upstream_model fallback, and rank cheapest by average cost per success.
                calls = {'mode': 'flaky', 'n': 0}

                class BenchHandler(BaseHTTPRequestHandler):
                    def do_POST(self):
                        length = int(self.headers.get('Content-Length') or 0)
                        _ = self.rfile.read(length) if length else b''
                        calls['n'] += 1
                        idx = calls['n']
                        mode = calls['mode']
                        if mode == 'flaky':
                            if idx == 1:
                                self.send_response(500)
                                self.send_header('Content-Type', 'application/json')
                                self.end_headers()
                                self.wfile.write(b'{"error":"upstream failed","usage":{"prompt_tokens":99,"completion_tokens":99}}')
                            elif idx == 2:
                                self.send_response(200)
                                self.send_header('Content-Type', 'application/json')
                                self.end_headers()
                                self.wfile.write(b'<!DOCTYPE html><html><body>WAF</body></html>')
                            elif idx == 3:
                                self.send_response(200)
                                self.send_header('Content-Type', 'application/json')
                                self.end_headers()
                                self.wfile.write(b'{"choices":[],"usage":{"prompt_tokens":50,"completion_tokens":50}}')
                            else:
                                time.sleep(0.03)
                                self.send_response(200)
                                self.send_header('Content-Type', 'application/json')
                                self.end_headers()
                                self.wfile.write(b'{"choices":[{"message":{"content":"ok"}}],"usage":{"prompt_tokens":3,"completion_tokens":1}}')
                        elif mode == 'all_html':
                            self.send_response(200)
                            self.send_header('Content-Type', 'text/html')
                            self.end_headers()
                            self.wfile.write(b'<html><body>Portal</body></html>')
                        elif mode == 'cost_rank':
                            self.send_response(200)
                            self.send_header('Content-Type', 'application/json')
                            self.end_headers()
                            if self.path.endswith('/p_bad/chat/completions'):
                                # Invalid completion carrying fabricated usage must not win cheapest.
                                self.wfile.write(b'{"error":"bad","usage":{"prompt_tokens":1,"completion_tokens":0}}')
                            else:
                                self.wfile.write(b'{"choices":[{"message":{"content":"ok"}}],"usage":{"prompt_tokens":1000000,"completion_tokens":0}}')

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
                        env=env, capture_output=True, text=True, encoding='utf-8', timeout=20,
                    )
                    assert bench_reply.returncode == 0, (bench_reply.returncode, bench_reply.stderr, bench_reply.stdout)
                    assert 'costs money' in bench_reply.stderr, bench_reply.stderr
                    bench_doc = json.loads(bench_reply.stdout)
                    row = bench_doc['results'][0]
                    assert row['runs'] == 4 and row['succeeded'] == 1 and row['failures'] == 3, row
                    assert row['prompt_tokens'] == 3 and row['completion_tokens'] == 1, row
                    assert row['latency_ms_min'] >= 20.0 and row['latency_ms_avg'] >= 20.0, row

                    calls['mode'] = 'all_html'
                    calls['n'] = 0
                    html_reply = subprocess.run(
                        [str(binary), '--config', str(bench_cfg), '--json', 'bench', '--model', 'm', '--runs', '1'],
                        env=env, capture_output=True, text=True, encoding='utf-8', timeout=20,
                    )
                    assert html_reply.returncode == 1, (html_reply.returncode, html_reply.stdout)
                    html_doc = json.loads(html_reply.stdout)
                    assert html_doc['results'][0]['status'] == 200 and html_doc['results'][0]['succeeded'] == 0, html_doc
                    assert 'HTML' in html_doc['results'][0]['error'], html_doc

                    # Cost ranking picks lowest per-success average via upstream_model pricing.
                    calls['mode'] = 'cost_rank'
                    calls['n'] = 0
                    price_cfg = root / 'bench_price.json'
                    base = f'http://127.0.0.1:{bench_srv.server_port}'
                    price_cfg.write_text(json.dumps({
                        'schema': 3,
                        'providers': [
                            {
                                'id': 'p_bad',
                                'base_url': f'{base}/p_bad',
                                'models': ['m-alias'],
                                'price_in_per_million': 0.001,
                            },
                            {
                                'id': 'p_bulk',
                                'base_url': f'{base}/p_bulk',
                                'models': ['real-m'],
                                'priority': 10,
                                'model_prices': {
                                    'real-m': {'price_in_per_million': 0.02, 'price_out_per_million': 0.0},
                                    'm-alias': {'price_in_per_million': 99.0, 'price_out_per_million': 0.0},
                                },
                            },
                            {
                                'id': 'p_single',
                                'base_url': f'{base}/p_single',
                                'models': ['m-alias'],
                                'priority': 20,
                                'price_in_per_million': 0.03,
                            },
                        ],
                        'routes': [{
                            'model': 'm-alias',
                            'targets': [
                                {'provider': 'p_bad', 'model': 'm-alias'},
                                {'provider': 'p_bulk', 'model': 'real-m'},
                                {'provider': 'p_single', 'model': 'm-alias'},
                            ],
                        }],
                    }), encoding='utf-8')
                    # Run 3 iterations cleanly via human table: p_bulk has total $0.06 vs $0.09,
                    # and each costs $0.02 vs $0.03 per successful request; p_bad fails.
                    human_reply = subprocess.run(
                        [str(binary), '--config', str(price_cfg), '--no-color', 'bench', '--model', 'm-alias', '--runs', '3'],
                        env=env, capture_output=True, text=True, encoding='utf-8', timeout=20,
                    )
                    assert human_reply.returncode == 0, (human_reply.returncode, human_reply.stdout, human_reply.stderr)
                    assert 'cheapest here: p_bulk → real-m ($0.0200/successful request)' in human_reply.stdout, human_reply.stdout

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
                        env=env, capture_output=True, text=True, encoding='utf-8', timeout=20,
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
