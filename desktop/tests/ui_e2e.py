"""Drive the native window against a mock gateway and assert the traffic it makes.

This is the half a pure-function test cannot reach: which request the window
sends when a person clicks, and whether a save carries what the gateway needs.
The mock is the observation point — it records method, path, headers and body,
so "renaming a relay keeps its key" is checked on the wire, not inferred.

First-run checks use an isolated in-process gateway; the remaining tests use
a mock. Only loopback, temporary configs and a private display are used.

    python3 tests/ui_e2e.py /path/to/gale-desktop --shots /tmp/lr-shots

Requires a display server (Xwayland is started when DISPLAY is unset) and
libXtst for synthetic input.
"""

import argparse
import ctypes
import http.client
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

# ── the mock gateway ────────────────────────────────────────────────────────

CONFIG = {
    "plugin_pages": [{"id": "claude-code", "title": {"en": "Fixture", "zh": "示例"}}],
    "relay_login_statuses": {"primary": "connected", "backup": "signed_out"},
    "path": "/tmp/gale-e2e/config.json",
    "exists": True,
    "config": {
        "server": {"host": "127.0.0.1", "port": 8787, "api_key": "", "api_key_source": "literal",
                   "routing_policy": "priority", "max_attempts": 3, "log_bodies": False,
                   "log_capacity": 200, "reload_on_change": False},
        "providers": [
            {
                "id": "primary", "name": "Primary", "base_url": "https://relay.example/v1",
                "api_key": "", "api_key_source": "literal", "enabled": True,
                "priority": 10, "weight": 2,
                "models": ["openai/gpt-4.1", "gpt-4o", "anthropic/claude_sonnet_4"],
            },
            {
                "id": "backup", "name": "Backup", "base_url": "https://backup.example/v1",
                "api_key": "${BACKUP_KEY}", "api_key_source": "env", "enabled": True,
                "priority": 20, "weight": 1, "models": ["gpt-4o", "claude-sonnet-4"],
            },
        ],
        "routes": [],
    },
    "validation": {"ok": True, "issues": []},
}

# Monitoring uses the same status response as the overview. Include history,
# relay health and model statistics so the detailed panels have data to draw.
STATUS = {"version": "0.5.1", "running": True, "uptime_sec": 3723,
          "total_requests": 12, "total_success": 11, "total_failure": 1,
          "active_requests": 0, "bytes_out": 204800,
          "tokens_prompt": 1200, "tokens_completion": 300,
          "latency_ms_avg": 84.5, "cost_usd": 0.0123,
          "breakers_open": 1, "traffic_bucket_sec": 3600,
          "cache_enabled": True, "cache_hits": 4, "cache_entries": 7,
          "hourly": [
              {"hour_unix": 1, "bucket_sec": 3600, "requests": 3, "successes": 3,
               "failures": 0, "bytes_out": 4096, "cost_usd": 0.001},
              {"hour_unix": 2, "bucket_sec": 3600, "requests": 5, "successes": 4,
               "failures": 1, "bytes_out": 10240, "cost_usd": 0.002},
              {"hour_unix": 3, "bucket_sec": 3600, "requests": 4, "successes": 4,
               "failures": 0, "bytes_out": 8192, "cost_usd": 0.003},
          ],
          "model_stats": [
              {"model": "gpt-4o", "requests": 8, "successes": 7, "failures": 1,
               "tokens_prompt": 800, "tokens_completion": 200, "cost_usd": 0.01,
               "latency_ms_avg": 62.0, "last_used_unix": 1},
              {"model": "claude-sonnet-4", "requests": 4, "successes": 4, "failures": 0,
               "tokens_prompt": 400, "tokens_completion": 100, "cost_usd": 0.0023,
               "latency_ms_avg": 120.0, "last_used_unix": 2},
          ],
          "providers": [
              {"provider": "primary", "requests": 7, "successes": 7,
               "failures": 0, "latency_ms_avg": 41.0},
              {"provider": "backup", "requests": 5, "successes": 4,
               "failures": 1, "latency_ms_avg": 130.0},
          ],
          "health": [
              {"provider": "backup", "state": "open", "last_error": "upstream refused"},
          ]}
LOGS = {"seq": 3, "entries": [
    {"time": "10:00:01", "kind": "chat", "model": "gpt-4o", "provider": "primary",
     "status": "200", "level": "info", "message": "ok", "request_id": "r1",
     "cache_status": "hit", "latency_ms": 12.5, "prompt_tokens": 10, "completion_tokens": 5},
    {"time": "10:00:02", "kind": "chat", "model": "claude-sonnet-4", "provider": "backup",
     "status": "502", "level": "error", "message": "upstream refused", "failover": True},
    {"time": "10:00:03", "kind": "system", "level": "warn", "message": "config reloaded"}]}
PLUGINS = {"supported": True, "plugins": [
    {"id": "claude-code", "enabled": True, "login": "oauth2_pkce", "login_provider": "claude-code",
     "login_status": "connected",
     "version": "0.5.1", "source": "gale", "official": True, "auto_update": "",
     "auto_update_effective": True, "pinned": False, "latest_version": "0.5.1",
     "update_available": False}]}
MARKET = {"entries": [
    {"id": "claude-code", "kind": "provider", "version": "0.5.1", "source": "gale",
     "url": "https://example.invalid/claude-code"},
    {"id": "model-map", "kind": "middleware", "version": "1.0.0", "source": "magpie-community",
     "url": "https://example.invalid/model-map"}]}
LOGIN = {"id": "s1", "url": "https://auth.example.invalid/authorize?x=1",
         "redirect_uri": "http://127.0.0.1:1/cb", "status": "pending"}


class Mock:
    """A gateway that answers the admin API and records every request."""

    def __init__(self):
        self.requests = []
        self.key = "test-key"
        self.lock = threading.Lock()
        self.polls = None
        self.saved = None
        self.market_gate = None
        self.models = ["gpt-4o"]

    def handle(self, handler):
        length = int(handler.headers.get("Content-Length") or 0)
        body = handler.rfile.read(length) if length else b""
        with self.lock:
            self.requests.append({
                "method": handler.command,
                "path": handler.path,
                "auth": handler.headers.get("Authorization", ""),
                "body": body.decode("utf-8", "replace"),
            })
        auth = handler.headers.get("Authorization", "")
        if handler.path.startswith("/__gale/") and auth != f"Bearer {self.key}":
            return self.reply(handler, 401, {"error": "unauthorized"})
        if handler.path == "/__gale/plugins/market" and self.market_gate is not None:
            self.market_gate.wait(timeout=60)
            try:
                return self.reply(handler, 502, {"error": "market unavailable"})
            except (BrokenPipeError, ConnectionResetError):
                return
        if handler.path == "/__gale/explain?model=deepseek-flash":
            return self.reply(handler, 200, {"candidates": [
                {"provider": "primary", "model": "gpt-4o", "selected": True,
                 "reason": "weighted_round_robin"},
                {"provider": "backup", "model": "gpt-4o", "skipped": True,
                 "reason": "circuit_open"},
            ]})
        if handler.command == "PUT" and handler.path == "/__gale/config":
            saved = json.loads(body)
            with self.lock:
                self.saved = saved
                # The gateway persists what it is given, so the next GET has to
                # answer with it. Without this the mock is a gateway that
                # forgets, and "a rename survives the next save" would fail for
                # a reason that has nothing to do with the window.
                CONFIG["config"] = saved["config"]
            return self.reply(handler, 200, {"ok": True, "saved": True})
        if handler.command == "POST" and handler.path == "/__gale/probe":
            return self.reply(handler, 200, {"reachable": True, "status": 200,
                                             "latency_ms": 12, "models": ["already-routed", "fresh-model"]})
        if handler.path in ("/__gale/plugins/market/install", "/__gale/plugins/install"):
            return self.reply(handler, 201, PLUGINS)
        if handler.path == "/__gale/plugins/check-updates":
            return self.reply(handler, 200, {"checked": [], "updated": [], "errors": [],
                                             "plugins": PLUGINS["plugins"]})
        if handler.path == "/__gale/plugins/update":
            return self.reply(handler, 200, PLUGINS)
        if handler.path == "/__gale/plugins/remove":
            return self.reply(handler, 200, {"supported": True, "plugins": []})
        if handler.path == "/__gale/plugins/workbuddy-provider/accounts":
            return self.reply(handler, 200, {"plugin": "workbuddy-provider", "accounts": [
                {"id": "wb-one", "name": "Work", "models": ["global:deepseek-v4.1-flash"],
                 "available_models": ["global:deepseek-v4.1-flash", "global:model-b"],
                 "enabled": True, "login_status": "connected", "usage": {"requests": 4, "successes": 4}},
                {"id": "wb-two", "name": "Personal", "enabled": False, "models": ["model-b"],
                 "login_status": "signed_out"}], "total": {"requests": 4, "successes": 4}})
        if handler.path == "/__gale/plugins/login/start":
            if self.polls is not None:
                return self.reply(handler, 200, dict(LOGIN, mode="poll", id="poll-id"))
            return self.reply(handler, 200, LOGIN)
        if handler.path == "/__gale/plugins/login/cancel":
            return self.reply(handler, 200, {"status": "signed_out"})
        if handler.path == "/__gale/plugins/login/complete":
            if self.polls is not None:
                self.polls += 1
                if self.polls == 1:
                    return self.reply(handler, 200, {"status": "pending"})
            return self.reply(handler, 200, {"status": "connected"})
        if handler.command == "POST" and handler.path == "/__gale/plugins":
            return self.reply(handler, 200, PLUGINS)
        if handler.path.startswith("/__gale/logs"):
            # The page polls by cursor (`?since=<last seq>`), so the mock answers
            # any cursor with the same window rather than only `since=0`.
            return self.reply(handler, 200, LOGS)
        page = {"/__gale/status": STATUS, "/__gale/config": CONFIG,
                "/__gale/plugins": PLUGINS,
                "/__gale/plugins/market": MARKET,
                "/v1/models": {"object": "list", "data": [{"id": name} for name in self.models]}}
        if handler.path in page:
            return self.reply(handler, 200, page[handler.path])
        return self.reply(handler, 404, {"error": "not found"})

    @staticmethod
    def reply(handler, status, payload):
        data = json.dumps(payload).encode()
        handler.send_response(status)
        handler.send_header("Content-Type", "application/json")
        handler.send_header("Content-Length", str(len(data)))
        handler.end_headers()
        handler.wfile.write(data)

    def index_of(self, predicate):
        """The position of the first matching request, or -1.

        Used to start a `wait_for` after a save that already happened.
        """
        with self.lock:
            for position, request in enumerate(self.requests):
                if predicate(request):
                    return position
        return -1

    def quiet(self, seconds=1.0, timeout=15.0):
        """The number of requests once no new one has arrived for `seconds`.

        A save triggers a refresh, so "nothing was written" cannot be asserted
        from a count taken the instant a dialog is dismissed — the previous
        action's own read may still be in flight.
        """
        deadline = time.time() + timeout
        while time.time() < deadline:
            with self.lock:
                count = len(self.requests)
            time.sleep(seconds)
            with self.lock:
                if len(self.requests) == count:
                    return count
        raise AssertionError("requests never went quiet")

    def wait_for(self, predicate, timeout=15.0, what="request", after=0):
        """The first request past `after` that matches.

        `after` matters when a test saves twice: without it, waiting for "a PUT"
        returns the first one and every assertion is made against the wrong body.
        """
        deadline = time.time() + timeout
        while time.time() < deadline:
            with self.lock:
                for request in self.requests[after:]:
                    if predicate(request):
                        return request
            time.sleep(0.05)
        raise AssertionError(f"no {what} arrived; saw {[r['path'] for r in self.requests]}")


# ── synthetic input ─────────────────────────────────────────────────────────

class XWindowAttributes(ctypes.Structure):
    """The Xlib structure, so `width`/`height` are read by name and not by a
    guessed offset into a long array."""

    _fields_ = [
        ("x", ctypes.c_int), ("y", ctypes.c_int),
        ("width", ctypes.c_int), ("height", ctypes.c_int),
        ("border_width", ctypes.c_int), ("depth", ctypes.c_int),
        ("visual", ctypes.c_void_p), ("root", ctypes.c_ulong),
        ("class", ctypes.c_int), ("bit_gravity", ctypes.c_int),
        ("win_gravity", ctypes.c_int), ("backing_store", ctypes.c_int),
        ("backing_planes", ctypes.c_ulong), ("backing_pixel", ctypes.c_ulong),
        ("save_under", ctypes.c_int), ("colormap", ctypes.c_ulong),
        ("map_installed", ctypes.c_int), ("map_state", ctypes.c_int),
        ("all_event_masks", ctypes.c_long), ("your_event_mask", ctypes.c_long),
        ("do_not_propagate_mask", ctypes.c_long), ("override_redirect", ctypes.c_int),
        ("screen", ctypes.c_void_p),
    ]


# display -> the app's own X window id and cached X11 connection.
_APP_WINDOWS = {}
_X11_CLIENTS = {}


class _XImage(ctypes.Structure):
    _fields_ = [
        ("width", ctypes.c_int),
        ("height", ctypes.c_int),
        ("xoffset", ctypes.c_int),
        ("format", ctypes.c_int),
        ("data", ctypes.POINTER(ctypes.c_ubyte)),
        ("byte_order", ctypes.c_int),
        ("bitmap_unit", ctypes.c_int),
        ("bitmap_bit_order", ctypes.c_int),
        ("bitmap_pad", ctypes.c_int),
        ("depth", ctypes.c_int),
        ("bytes_per_line", ctypes.c_int),
        ("bits_per_pixel", ctypes.c_int),
        ("red_mask", ctypes.c_ulong),
        ("green_mask", ctypes.c_ulong),
        ("blue_mask", ctypes.c_ulong),
        ("obdata", ctypes.c_void_p),
    ]


class X11:
    """Click and type through XTest, in coordinates relative to the app window.

    The window is located by name rather than assumed at 0,0: the operator's
    session may place it anywhere, and a click that lands in a terminal is a
    false pass waiting to happen.
    """

    def __init__(self, display, title="gale"):
        self.xlib = ctypes.CDLL("libX11.so.6")
        self.xtst = ctypes.CDLL("libXtst.so.6")
        self.xlib.XOpenDisplay.restype = ctypes.c_void_p
        self.display = self.xlib.XOpenDisplay(display.encode())
        if not self.display:
            raise RuntimeError(f"cannot open display {display}")
        self.xlib.XStringToKeysym.restype = ctypes.c_ulong
        self.xlib.XKeysymToKeycode.restype = ctypes.c_ubyte
        self.xlib.XFlush.argtypes = [ctypes.c_void_p]
        self.xlib.XkbLockModifiers.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_uint, ctypes.c_uint]
        self.xlib.XDefaultRootWindow.restype = ctypes.c_ulong
        self.window, self.origin = self._find(title)
        # The root is not the window: Xwayland scales the app into the space it
        # reports, so a coordinate read off a screenshot has to be converted back
        # before it means anything to XTest.
        attributes = XWindowAttributes()
        self.xlib.XGetWindowAttributes(self._display(), ctypes.c_ulong(self.window),
                                       ctypes.byref(attributes))
        self.size = (attributes.width, attributes.height)
        # No window manager runs on this display, so no one else sets focus and
        # key events would land on whatever the pointer happens to be over.
        self.xlib.XSetInputFocus(self._display(), ctypes.c_ulong(self.window), 2, 0)
        self.xlib.XFlush(self._display())
        time.sleep(0.3)
        # Remember the window for `screenshot`/`frame_mean`: on this private
        # display the root window keeps the pixels it had when the app was
        # mapped, so capturing the root returns a stale picture and every
        # "did the screen change?" assertion reads the past.
        _APP_WINDOWS[display] = self.window
        _X11_CLIENTS[display] = self

    def _display(self):
        return ctypes.c_void_p(self.display)

    def _find(self, title, timeout=15.0):
        """The top-level window whose name is `title`, as (x, y) on the root."""
        root = self.xlib.XDefaultRootWindow(self._display())
        deadline = time.time() + timeout
        while time.time() < deadline:
            found = self._walk(root, title, 0)
            if found:
                return found
            time.sleep(0.2)
        raise AssertionError(f"no window titled {title!r} appeared")

    def _walk(self, window, title, depth):
        if depth > 4:
            return None
        name = ctypes.c_char_p()
        if self.xlib.XFetchName(self._display(), ctypes.c_ulong(window),
                                ctypes.byref(name)) and name.value:
            if name.value.decode("utf-8", "replace") == title:
                x, y = ctypes.c_int(0), ctypes.c_int(0)
                child = ctypes.c_ulong()
                self.xlib.XTranslateCoordinates(
                    self._display(), ctypes.c_ulong(window),
                    self.xlib.XDefaultRootWindow(self._display()),
                    0, 0, ctypes.byref(x), ctypes.byref(y), ctypes.byref(child))
                return (window, (x.value, y.value))
        root_return, parent_return = ctypes.c_ulong(), ctypes.c_ulong()
        children = ctypes.POINTER(ctypes.c_ulong)()
        count = ctypes.c_uint()
        if not self.xlib.XQueryTree(self._display(), ctypes.c_ulong(window),
                                    ctypes.byref(root_return), ctypes.byref(parent_return),
                                    ctypes.byref(children), ctypes.byref(count)):
            return None
        try:
            for index in range(count.value):
                found = self._walk(children[index], title, depth + 1)
                if found:
                    return found
        finally:
            if children:
                self.xlib.XFree(children)
        return None

    def move(self, x, y):
        self.xtst.XTestFakeMotionEvent(self._display(), -1, self.origin[0] + int(x),
                                       self.origin[1] + int(y), 0)
        self.xlib.XFlush(self._display())

    def click(self, x, y):
        self.move(x, y)
        time.sleep(0.15)
        self.xtst.XTestFakeButtonEvent(self._display(), 1, True, 0)
        self.xtst.XTestFakeButtonEvent(self._display(), 1, False, 0)
        self.xlib.XFlush(self._display())
        time.sleep(0.4)

    def mouse_wheel(self, x, y, notches, down=True):
        """Scroll the pane under (x, y) by `notches` wheel clicks.

        Buttons 4 and 5 are the wheel on an X11 core pointer. One notch per
        flush, with a pause between: this toolkit coalesces a burst of wheel
        events into a single scroll step, so firing twenty at once scrolls one
        line and the assertion lands on the wrong row.
        """
        self.move(x, y)
        time.sleep(0.15)
        button = 5 if down else 4
        for _ in range(notches):
            self.xtst.XTestFakeButtonEvent(self._display(), button, True, 0)
            self.xtst.XTestFakeButtonEvent(self._display(), button, False, 0)
            self.xlib.XFlush(self._display())
            time.sleep(0.12)
        time.sleep(0.4)

    def _press(self, name, down=True):
        if name in ("Control_L", "Control_R"):
            xkb_core_keyboard = 0x0100
            control_mask = 4
            self.xlib.XkbLockModifiers(self._display(), xkb_core_keyboard,
                                       control_mask, control_mask if down else 0)
            self.xlib.XFlush(self._display())
            return
        keysym = self.xlib.XStringToKeysym(name.encode())
        keycode = self.xlib.XKeysymToKeycode(self._display(), keysym)
        self.xtst.XTestFakeKeyEvent(self._display(), keycode, bool(down), 0)
        self.xlib.XFlush(self._display())

    def key(self, name):
        self._press(name, True)
        self._press(name, False)

    def type(self, text):
        """Type ASCII through XTest, locking XKB modifiers for shifted keys.

        On the private Xwayland used by this test, injected Shift_L key events
        did not set the Shift bit on following key events (verified by reading
        their state with XNextEvent). XkbLockModifiers does set that bit, so use
        it for uppercase letters and the shifted half of the US keyboard.
        """
        # XStringToKeysym resolves keysym *names*, not characters: it returns 0
        # for every punctuation mark, and a zero keysym is a zero keycode that
        # XTest silently drops. A colon vanished this way once and turned
        # `https://` into `https//`, which the app rejected without a word.
        # Every printable ASCII symbol therefore needs its name here.
        names = {" ": "space", "-": "minus", ".": "period", "/": "slash",
                 "=": "equal", ",": "comma", ";": "semicolon", "'": "apostrophe",
                 "[": "bracketleft", "]": "bracketright", "\\": "backslash",
                 "`": "grave", "\n": "Return",
                 # the shifted half of a US layout
                 "!": "exclam", "@": "at", "#": "numbersign", "$": "dollar",
                 "%": "percent", "^": "asciicircum", "&": "ampersand",
                 "*": "asterisk", "(": "parenleft", ")": "parenright",
                 "_": "underscore", "+": "plus", "{": "braceleft",
                 "}": "braceright", "|": "bar", ":": "colon",
                 "\"": "quotedbl", "<": "less", ">": "greater",
                 "?": "question", "~": "asciitilde"}
        # XkbUseCoreKbd and ShiftMask from X11/XKBlib.h.
        xkb_core_keyboard = 0x0100
        shift_mask = 1
        # Characters whose keysym only exists on the shifted half of the layout.
        shifted_symbols = set("!@#$%^&*()_+{}|:\"<>?~")
        for character in text:
            shifted = character.isupper() or character in shifted_symbols
            keysym = names.get(character, character.lower() if character.isupper() else character)
            # The modifier has to be on the server's books before the key event
            # that uses it. Firing all three through one flush races: the same
            # call produced `https://` on one run and `https//` on the next, so
            # each edge is flushed and allowed to land on its own.
            if shifted:
                self.xlib.XkbLockModifiers(self._display(), xkb_core_keyboard,
                                           shift_mask, shift_mask)
                self.xlib.XFlush(self._display())
                time.sleep(0.05)
            try:
                self.key(keysym)
            finally:
                if shifted:
                    time.sleep(0.05)
                    self.xlib.XkbLockModifiers(self._display(), xkb_core_keyboard,
                                               shift_mask, 0)
                    self.xlib.XFlush(self._display())
            # Each keystroke re-composes the field; typing faster than it can
            # re-render drops characters.
            time.sleep(0.28)
        time.sleep(0.4)

# Sidebar rows are clicked by coordinate: the navigation pane has no per-item
# accessibility hooks on this toolkit. These offsets are measured against the
# header block above it (title, address, role line), so adding a header line
# shifts every row — check 03-overview.png before changing the layout.
def navigate(x11, display, mock, y, path, attempts=3):
    """Click a sidebar row until the page's own read is on the wire.

    The previous step may have left a dialog up for a moment while its task
    finishes, and a click that lands on that overlay is swallowed. Retrying the
    click is what makes the step about the page rather than about timing.
    """
    start = len(mock.requests)
    for _ in range(attempts):
        before = frame_value(display)
        x11.click(57, y)
        deadline = time.time() + 5.0
        while time.time() < deadline:
            if any(r["path"] == path for r in mock.requests[start:]):
                try:
                    wait_frame_change(display, before, timeout=8.0)
                except AssertionError:
                    pass
                time.sleep(0.5)
                settle(display, quiet=1.5)
                return
            time.sleep(0.1)
    raise AssertionError(f"clicking the row at y={y} never opened {path}")


def press(x11, display, mock, x, y, predicate, what, attempts=3):
    """Click a button until the request it owns is on the wire.

    A page that reloads after the previous action re-lays out its rows, so the
    pixel that held "Remove" a moment ago may hold nothing now. Retrying is what
    keeps the assertion about the button rather than about where it landed.
    """
    start = len(mock.requests)
    for _ in range(attempts):
        x11.click(x, y)
        deadline = time.time() + 5.0
        while time.time() < deadline:
            for request in list(mock.requests[start:]):
                if predicate(request):
                    settle(display)
                    return request
            time.sleep(0.1)
        settle(display)
    raise AssertionError(f"clicking ({x},{y}) never produced {what}; "
                         f"saw {[r['path'] for r in mock.requests[start:]]}")


def _xget_bgrx(display):
    """Capture the target window directly from X11 as packed (width, height, BGRX bytes)."""
    client = _X11_CLIENTS.get(display)
    if client is None:
        return None
    xlib = client.xlib
    if not hasattr(xlib, "_gale_ximage_setup"):
        xlib.XGetImage.restype = ctypes.POINTER(_XImage)
        xlib.XGetImage.argtypes = [
            ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_int,
            ctypes.c_uint, ctypes.c_uint, ctypes.c_ulong, ctypes.c_int,
        ]
        xlib.XDestroyImage.restype = ctypes.c_int
        xlib.XDestroyImage.argtypes = [ctypes.POINTER(_XImage)]
        xlib._gale_ximage_setup = True
    dpy = client._display()
    win = _APP_WINDOWS.get(display) or xlib.XDefaultRootWindow(dpy)
    attrs = XWindowAttributes()
    if not xlib.XGetWindowAttributes(dpy, ctypes.c_ulong(win), ctypes.byref(attrs)):
        return None
    if attrs.map_state != 2:
        return None
    w, h = attrs.width, attrs.height
    if w <= 0 or h <= 0:
        return None
    img = xlib.XGetImage(dpy, ctypes.c_ulong(win), 0, 0, w, h, 0xFFFFFFFF, 2)  # ZPixmap
    if not img:
        return None
    try:
        xi = img.contents
        if (xi.bits_per_pixel != 32 or xi.byte_order != 0 or
                xi.red_mask != 0xFF0000 or xi.green_mask != 0xFF00 or xi.blue_mask != 0xFF):
            return None
        stride = xi.bytes_per_line
        buf = ctypes.string_at(xi.data, stride * h)
        if stride != w * 4:
            row_w = w * 4
            buf = b"".join(buf[y * stride:y * stride + row_w] for y in range(h))
        return w, h, buf
    finally:
        xlib.XDestroyImage(img)


def _target(display):
    """The window to capture: the app's, or the root before it is known."""
    window = _APP_WINDOWS.get(display)
    return hex(window) if window else "root"


def magick_command(operation):
    """Select the ImageMagick 7 CLI or the corresponding ImageMagick 6 tool."""
    if shutil.which("magick"):
        return ["magick"] if operation == "convert" else ["magick", operation]
    return [operation]


def screenshot(display, path):
    """Save the same app-window pixels used by the frame assertions."""
    snap = _xget_bgrx(display)
    if snap is not None:
        width, height, pixels = snap
        subprocess.run([*magick_command("convert"), "-size", f"{width}x{height}", "-depth", "8",
                        "bgra:-", "-alpha", "off", path], input=pixels, check=True)
        return
    subprocess.run([*magick_command("import"), "-display", display, "-window", _target(display), path],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


# ── the run ─────────────────────────────────────────────────────────────────

def frame_mean(display):
    """The average pixel of the app window, as a cheap frame fingerprint."""
    return f"{frame_value(display):.3f}"


def frame_value(display, *, region=None):
    """The same fingerprint as a number, so it can be compared with a tolerance."""
    snap = _xget_bgrx(display)
    if snap is not None:
        w, h, raw = snap
        if region is not None:
            x, y, width, height = region
            stride = w * 4
            width, height = min(width, w - x), min(height, h - y)
            raw = b"".join(raw[row * stride + x * 4:row * stride + (x + width) * 4]
                           for row in range(y, y + height))
            w, h = width, height
        rgb_sum = sum(raw[0::4]) + sum(raw[1::4]) + sum(raw[2::4])
        return (rgb_sum * 257.0) / (w * h * 3.0)
    capture = [*magick_command("import"), "-display", display, "-window", _target(display)]
    if region is not None:
        x, y, width, height = region
        capture += ["-crop", f"{width}x{height}+{x}+{y}"]
    raw = subprocess.run([*capture, "png:-"], check=True, capture_output=True).stdout
    out = subprocess.run([*magick_command("convert"), "-", "-format", "%[mean]", "info:"], input=raw,
                         check=True, capture_output=True)
    return float(out.stdout.decode().strip())


# Heading region; also used to detect the config dialog's dim overlay.
TITLE_REGION = (245, 22, 185, 38)


def title_pixels(display):
    """Capture the heading, which can change without changing its mean brightness."""
    x, y, width, height = TITLE_REGION
    snap = _xget_bgrx(display)
    if snap is not None:
        stride = snap[0] * 4
        raw = snap[2]
        return b"".join(raw[row * stride + x * 4:row * stride + (x + width) * 4]
                        for row in range(y, y + height))
    return subprocess.check_output([
        *magick_command("import"), "-display", display, "-window", _target(display),
        "-crop", f"{width}x{height}+{x}+{y}", "-depth", "8", "rgb:-",
    ])


def badge_color(display):
    """Inspect the top sidebar status region for quiet online vs warn/error StatusTag pixels."""
    snap = _xget_bgrx(display)
    if snap is not None:
        w, h, raw = snap
        offsets = ((y * w + x) * 4 for y in range(48, min(86, h))
                   for x in range(20, min(120, w)))
        pixels = ((raw[off + 2], raw[off + 1], raw[off]) for off in offsets)
    else:
        raw = subprocess.run([*magick_command("import"), "-display", display, "-window", _target(display),
                              "-crop", "100x38+20+48", "-depth", "8", "rgb:-"],
                             check=True, capture_output=True).stdout
        pixels = zip(raw[0::3], raw[1::3], raw[2::3])

    saw_warn = False
    for r, g, b in pixels:
        # Light/dark error foreground or soft red background.
        if (r >= 170 and g <= 70 and b <= 70) or (r >= 220 and g <= 185 and b <= 185):
            return "error"
        # Light/dark warning foreground.
        if (r >= 170 and 70 <= g <= 220 and b <= 90) or (r >= 230 and g >= 195 and b <= 110):
            saw_warn = True
    return "warn" if saw_warn else "online"


BADGE_OK = {"online"}
BADGE_ERROR = {"error"}
_HOTPINK_RE = re.compile(rb"(?=[\xae-\xba][\x63-\x6f][\xf9-\xff])", re.DOTALL)


def assert_no_fallback_paint(display, what):
    """Fail if GTK4's GskCairoRenderer drew its #FF69B4 fallback rectangle."""
    snap = _xget_bgrx(display)
    if snap is not None:
        w, h, raw = snap
        hits = sum(1 for m in _HOTPINK_RE.finditer(raw) if (m.start() & 3) == 0)
        ratio = hits / (w * h)
        assert ratio <= 0.001, (
            f"{what}: detected GTK fallback hotpink (#FF69B4) area ratio={ratio:.4f}"
        )
        return
    raw = subprocess.run([*magick_command("import"), "-display", display, "-window", _target(display),
                          "png:-"], check=True, capture_output=True).stdout
    out = subprocess.run(
        [*magick_command("convert"), "-", "-fuzz", "2%", "-fill", "black", "+opaque", "rgb(255,105,180)",
         "-format", "%[fx:mean]", "info:"],
        input=raw, check=True, capture_output=True,
    )
    ratio = float(out.stdout.decode().strip())
    assert ratio <= 0.001, (
        f"{what}: detected GTK fallback hotpink (#FF69B4) area ratio={ratio:.4f}"
    )


# A text field draws a blinking caret. That repaint is a few pixels of a
# 936x660 window, so it moves the frame mean by well under two units while a page
# change moves it by hundreds. `settle` therefore compares with a tolerance:
# without one, a focused field never looks still and every wait times out.
# Measured on a dialog with a focused field: consecutive frames differ by 1.7.
STILL = 5.0


def wait_frame_change(display, baseline, timeout=30.0, *, region=None):
    """Wait until the picture differs from `baseline` by more than a caret.

    `settle` only waits for a frame to become stable. On this software X11
    path a click can be followed by several stable old frames before the new
    page paints, so 'stable' alone took screenshots of the previous page.
    """
    deadline = time.time() + timeout
    while time.time() < deadline:
        if abs(frame_value(display, region=region) - baseline) > STILL:
            return
        time.sleep(0.12)
    raise AssertionError("the window never left the previous frame")


def settle(display, quiet=0.7, timeout=30.0):
    """Wait until the frame stops changing.

    The private Xwayland renders in software: a page with a few rows takes
    seconds to paint, so a fixed sleep either clicks into "Loading..." or
    doubles the run time. Waiting on the pixels is both faster and correct.
    """
    deadline = time.time() + timeout
    last = frame_value(display)
    stable_since = time.time()
    while time.time() < deadline:
        time.sleep(0.12)
        current = frame_value(display)
        if abs(current - last) > STILL:
            last = current
            stable_since = time.time()
        elif time.time() - stable_since >= quiet:
            return
    raise AssertionError("the window never stopped repainting")


def start_display():
    """A private X11 server (Xwayland under Wayland, or Xvfb in headless CI),
    so the operator's session is untouched.

    The application is then pinned to the X11 backend: a GTK4 window on the
    session's own Wayland compositor is not an X11 window, so XTest cannot type
    into it and XFetchName cannot find it.
    """
    if os.environ.get("WAYLAND_DISPLAY"):
        cmd = ["Xwayland", "-displayfd", "1", "-geometry", "1024x720"]
        label, delay = "Xwayland", 0.8
    elif shutil.which("Xvfb"):
        # The fixed click coordinates were measured in a 936×740 window.
        # GTK clamps its requested window size to the virtual screen.
        cmd = ["Xvfb", "-displayfd", "1", "-screen", "0", "936x740x24"]
        label, delay = "Xvfb", 0.5
    elif os.environ.get("DISPLAY"):
        return None, os.environ["DISPLAY"]
    else:
        raise RuntimeError("no Wayland session (Xwayland) or Xvfb; set DISPLAY")
    process = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    number = process.stdout.readline().strip()
    if not number:
        process.kill()
        raise RuntimeError(f"{label} did not report a display")
    time.sleep(delay)
    return process, f":{number}"


def window_env(display, lang, state_dir):
    """The application's environment: X11 only, on the private display."""
    env = dict(os.environ)
    env["DISPLAY"] = display
    env["GDK_BACKEND"] = "x11"
    env["GALE_NO_UPDATE_CHECK"] = "1"
    env["GALE_LANG"] = lang
    env["GALE_CONFIG"] = str(Path(state_dir) / "config.json")
    env["GALE_STATE_DIR"] = str(Path(state_dir) / "state")
    env.pop("WAYLAND_DISPLAY", None)
    return env


def verify_relay_login_status(x11, display, mock, shots):
    """Two relays carry different login statuses; the page must render both."""
    navigate(x11, display, mock, 182, "/__gale/config")
    mock.wait_for(lambda r: r["path"] == "/__gale/config", what="relay status config read")
    settle(display)
    # The mock hands primary=connected and backup=signed_out. Both cards must
    # paint from the same document; parsePage mapping is covered by test_console.
    assert_no_fallback_paint(display, "relay login statuses")
    if shots:
        screenshot(display, os.path.join(shots, "relay-login-status.png"))


def verify_mapping(x11, display, mock, shots, expected_name):
    navigate(x11, display, mock, 218, "/__gale/config")
    settle(display)
    before = frame_value(display, region=TITLE_REGION)
    x11.click(785, 108)  # Auto-route
    deadline = time.monotonic() + 20
    while frame_value(display, region=TITLE_REGION) > before - 2000:
        if time.monotonic() >= deadline:
            raise AssertionError("automatic route preview did not open")
        time.sleep(0.2)
    settle(display)
    if shots:
        screenshot(display, os.path.join(shots, "08-mapping-preview.png"))
    # Wait for the changed rows, not a hover ripple on the clicked button.
    def click_and_wait(x, y, region):
        previous = frame_value(display, region=region)
        x11.click(x, y)
        wait_frame_change(display, previous, region=region)
        settle(display)

    click_and_wait(861, 275, (60, 318, 580, 150))  # Expand the first candidate chain.
    if shots:
        screenshot(display, os.path.join(shots, "08-mapping-details.png"))
    click_and_wait(861, 275, (60, 318, 580, 150))
    click_and_wait(58, 355, (725, 342, 70, 26))  # The row changes from single relay to skipped.
    if shots:
        screenshot(display, os.path.join(shots, "08-mapping-selection.png"))
    applied = press(x11, display, mock, 836, 587, lambda r: r["method"] == "PUT", "mapping save")
    mapped = json.loads(applied["body"])["config"]
    routes = mapped["routes"]
    assert [route["model"] for route in routes] == ["claude-sonnet-4", "gpt-4o"], routes
    by_model = {route["model"]: route for route in routes}
    assert by_model["claude-sonnet-4"]["targets"] == [
        {"provider": "primary", "model": "anthropic/claude_sonnet_4"},
        {"provider": "backup", "model": "claude-sonnet-4"},
    ], by_model["claude-sonnet-4"]["targets"]
    assert by_model["gpt-4o"]["targets"] == [
        {"provider": "primary", "model": "gpt-4o"},
        {"provider": "backup", "model": "gpt-4o"},
    ], by_model["gpt-4o"]["targets"]
    assert "gpt-4.1" not in by_model, "an unchecked proposal is not applied"
    assert mapped["providers"][0]["api_key"] == "", "applying a mapping keeps the stored key"
    assert "api_key_clear" not in mapped["providers"][0]
    assert mapped["providers"][1]["api_key"] == "${BACKUP_KEY}"
    assert mapped["providers"][0]["name"] == expected_name, "the relay name survives"
    deadline = time.monotonic() + 20
    while frame_value(display, region=TITLE_REGION) < before - 2000:
        if time.monotonic() >= deadline:
            raise AssertionError("automatic route preview did not close after save")
        time.sleep(0.2)
    settle(display)
    if shots:
        screenshot(display, os.path.join(shots, "09-mapping-applied.png"))
    return mapped


def verify_relay_creation(x11, display, mock, shots):
    """Detect models from an unsaved draft and save the relay with collision-safe routes."""
    CONFIG["config"]["routes"].append({"model": "already-routed", "enabled": True,
                                      "targets": [{"provider": "primary", "model": "gpt-4o"}]})
    original_routes = json.loads(json.dumps(CONFIG["config"]["routes"]))
    navigate(x11, display, mock, 182, "/__gale/config")
    before_open = frame_value(display)
    x11.click(869, 107)
    wait_frame_change(display, before_open)
    settle(display, quiet=1.5)
    if shots:
        screenshot(display, os.path.join(shots, "add-01-form.png"))
    x11.click(200, 298)
    x11.type("My Relay")
    x11.click(650, 298)
    x11.type("my-relay")
    x11.click(400, 359)
    x11.type("easy-relay.example/v1/chat/completions")
    x11.click(400, 420)
    x11.type("\u0024{NEW_RELAY_KEY}")
    before_detection = frame_value(display)
    detected = press(x11, display, mock, 460, 543,
                     lambda r: r["path"] == "/__gale/probe", "draft model discovery")
    request = json.loads(detected["body"])
    assert request["base_url"] == "https://easy-relay.example/v1", request["base_url"]
    assert request["api_key"] == "\u0024{NEW_RELAY_KEY}", "probe preserves the key reference"
    wait_frame_change(display, before_detection)
    settle(display)
    if shots:
        screenshot(display, os.path.join(shots, "add-02-models.png"))
    saved = press(x11, display, mock, 849, 645,
                  lambda r: r["method"] == "PUT", "save relay and routes")
    config = json.loads(saved["body"])["config"]
    relay = config["providers"][-1]
    assert relay["id"] == "my-relay", relay["id"]
    assert relay["name"] == "My Relay", relay["name"]
    assert relay["models"] == ["already-routed", "fresh-model"], relay["models"]
    assert relay["api_key"] == "\u0024{NEW_RELAY_KEY}"
    assert config["providers"][1]["api_key"] == "\u0024{BACKUP_KEY}"
    assert config["routes"][:-1] == original_routes, "existing routes survive unchanged"
    route = config["routes"][-1]
    assert route["model"] == "fresh-model", route
    assert route["targets"] == [{"provider": relay["id"], "model": "fresh-model"}], route
    print("PASS: relay detection, URL normalization, model selection, automatic routes and secret references")


def verify_plugin_sources(x11, display, mock):
    navigate(x11, display, mock, 290, "/__gale/plugins")
    settle(display)

    def install(source):
        before = frame_value(display)
        x11.click(875, 103)  # Install plugin
        wait_frame_change(display, before)
        settle(display, quiet=1.5)
        x11.click(310, 355)  # Plugin source
        x11.type(source)
        modal = frame_value(display)
        reply = press(x11, display, mock, 859, 461,
                      lambda r: r["path"] == "/__gale/plugins/install", "plugin install")
        assert reply["method"] == "POST"
        after_post = mock.requests.index(reply) + 1
        mock.wait_for(lambda r: r["path"] == "/__gale/plugins" and r["method"] == "GET",
                      after=after_post, what="post-install plugin list refresh")
        wait_frame_change(display, modal)
        settle(display, quiet=1.5)
        return json.loads(reply["body"])

    assert install("npm:example") == {"id": "", "source": "npm:example"}
    with tempfile.TemporaryDirectory(prefix="gale-src-") as directory:
        path = os.path.join(directory, "x.zip")
        with zipfile.ZipFile(path, "w") as archive:
            archive.writestr("package/index.mjs", "export default {}")
        body = install(path)
        assert body == {"folder": "x", "files": [{"path": "index.mjs", "source": "export default {}"}]}, body
    print("PASS: desktop installs from npm input and uploads ZIP contents without sending the local path")


def verify_lazy_market(x11, display, mock, shots):
    is_market = lambda r: r["path"] == "/__gale/plugins/market"
    mock.market_gate = threading.Event()
    try:
        navigate(x11, display, mock, 290, "/__gale/plugins")
        assert not any(map(is_market, mock.requests)), "opening Installed must not request the market"
        press(x11, display, mock, 381, 154, is_market, "market tab read")
        settle(display, quiet=1.5)
        x11.click(294, 154)  # Installed while the market request is still pending.
        settle(display, quiet=1.5)
        assert not mock.market_gate.is_set()
        toggled = press(x11, display, mock, 661, 266,
                        lambda r: r["path"] == "/__gale/plugins" and r["method"] == "POST",
                        "installed plugin toggle while market is pending")
        assert json.loads(toggled["body"]) == {"id": "claude-code", "enabled": False}
        mock.market_gate.set()
        mock.wait_for(lambda r: r["path"] == "/__gale/plugins" and r["method"] == "GET",
                      after=mock.requests.index(toggled) + 1, what="installed list reload")
        settle(display, quiet=1.5)
        press(x11, display, mock, 381, 154, is_market, "market retry")
        settle(display, quiet=1.5)
        if shots:
            screenshot(display, os.path.join(shots, "market-unavailable.png"))
        x11.click(294, 154)
        settle(display, quiet=1.5)
        press(x11, display, mock, 661, 266,
              lambda r: r["path"] == "/__gale/plugins" and r["method"] == "POST",
              "installed plugin toggle after market failure")
    finally:
        mock.market_gate.set()
    print("PASS: market starts on tab selection and its pending/failure states leave Installed usable")


def verify_plugin_login(x11, display, mock, shots):
    navigate(x11, display, mock, 362, "/__gale/plugins")
    if shots:
        screenshot(display, os.path.join(shots, "11b-plugin-page.png"))

    options_idx = len(mock.requests)
    options = press(x11, display, mock, 843, 363,
                    lambda r: r["method"] == "POST" and r["path"] == "/__gale/plugins",
                    "standalone options save")
    assert json.loads(options["body"]) == {"id": "claude-code", "options": {}}
    post_idx = mock.requests.index(options, options_idx)
    mock.wait_for(lambda r: r["method"] == "GET" and r["path"] == "/__gale/plugins",
                  after=post_idx + 1, what="standalone options refresh")
    settle(display)

    # 7. Installed plugins load independently of the market.
    nav_mark = len(mock.requests)
    navigate(x11, display, mock, 290, "/__gale/plugins")
    assert not any(r["path"] == "/__gale/plugins/market" for r in mock.requests[nav_mark:])
    time.sleep(0.5)
    settle(display)
    # Opening the page reads the login state and nothing else. A login that
    # started here would refresh a token the operator never asked for.
    assert not [r for r in mock.requests if r["path"].endswith("/plugins/login/start")], \
        "opening the plugin page must not start a login"
    assert not [r for r in mock.requests if r["path"].endswith("/plugins/login/complete")], \
        "opening the plugin page must not complete a login"
    if shots:
        screenshot(display, os.path.join(shots, "12-plugins.png"))

    # 8. A login is started on request and cancelled on request. Neither
    #    step may be reached by merely opening the page.
    started = press(x11, display, mock, 725, 266,
                    lambda r: r["path"].endswith("/plugins/login/start"), "login start")
    assert started["method"] == "POST", started["method"]
    # `/plugins/login/start` names the provider; only the later complete and
    # cancel calls carry the session id the start answered with.
    assert json.loads(started["body"])["provider"] == "claude-code", started["body"]
    settle(display, quiet=1.5)
    if shots:
        screenshot(display, os.path.join(shots, "13-login-dialog.png"))
    assert len([r for r in mock.requests if r["path"].endswith("/plugins/login/start")]) == 1, \
        "one click must start exactly one login"

    cancelled = press(x11, display, mock, 856, 476,
                      lambda r: r["path"].endswith("/plugins/login/cancel"), "login cancel")
    assert json.loads(cancelled["body"])["id"] == "s1", cancelled["body"]
    settle(display, quiet=1.5)

    # 8b. The native OAuth dialog is exercised all the way through: start,
    # read the address on screen, paste the callback, and complete. This
    # is the flow described in plugins.md — cancel alone is not enough.
    started = press(x11, display, mock, 725, 266,
                    lambda r: r["path"].endswith("/plugins/login/start"), "login start again")
    assert json.loads(started["body"])["provider"] == "claude-code", started["body"]
    settle(display, quiet=1.5)
    x11.click(470, 434)          # the callback URL field in the login dialog
    x11.type("http://127.0.0.1:1/cb?code=abc")
    settle(display, quiet=1.5)
    if shots:
        screenshot(display, os.path.join(shots, "13b-login-callback.png"))
    completed = press(x11, display, mock, 145, 476,
                      lambda r: r["path"].endswith("/plugins/login/complete"),
                      "login complete")
    assert json.loads(completed["body"])["id"] == "s1", completed["body"]
    assert json.loads(completed["body"])["callback"] == "http://127.0.0.1:1/cb?code=abc", \
        completed["body"]
    settle(display)
    if shots:
        screenshot(display, os.path.join(shots, "13c-login-complete.png"))

    mock.polls = 0
    press(x11, display, mock, 725, 266,
          lambda r: r["path"].endswith("/plugins/login/start"), "poll login")
    settle(display)
    if shots:
        screenshot(display, os.path.join(shots, "13d-login-poll.png"))
    deadline = time.time() + 12
    while mock.polls < 2 and time.time() < deadline:
        time.sleep(0.1)
    assert mock.polls == 2, mock.polls
    assert [json.loads(r["body"]) for r in mock.requests
            if r["path"].endswith("/plugins/login/complete")][-2:] == [
                {"id": "poll-id", "callback": ""}] * 2
    mock.polls = None
    settle(display)



def verify_first_key(binary, display):
    for skip in (False, True):
        with tempfile.TemporaryDirectory(prefix="gale-first-key-") as work:
            env = window_env(display, "zh", work)
            env["GALE_NO_PLUGIN_AUTO_UPDATE"] = "1"
            config = Path(env["GALE_CONFIG"])
            state = Path(env["GALE_STATE_DIR"])
            process = subprocess.Popen([binary, "--serve", "--quiet", "--port", "0"],
                                       env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            try:
                x11 = X11(display)
                settle(display)
                assert not config.exists() and not list(state.glob("gale-*.pid"))
                if skip:
                    x11.click(468, 503)
                else:
                    x11.click(292, 382)  # Generate
                    settle(display)
                    x11.click(468, 456)  # Save and start
                deadline = time.monotonic() + 10
                while not (config.exists() and list(state.glob("gale-*.pid"))):
                    assert process.poll() is None and time.monotonic() < deadline, "first-run startup failed"
                    time.sleep(0.1)
                server = json.loads(config.read_text())["server"]
                assert server["port"] == 8787, "temporary port persisted"
                key = server.get("api_key", "")
                assert bool(key) != skip, "gateway key choice not saved"
                port = json.loads(next(state.glob("gale-*.pid")).read_text())["port"]
                for path in ("/v1/models", "/__gale/status"):
                    for token in ("", key) if key else ("",):
                        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                        try:
                            headers = {"Authorization": f"Bearer {token}"} if token else {}
                            conn.request("GET", path, headers=headers)
                            assert conn.getresponse().status == (200 if skip or token else 401), path
                        finally:
                            conn.close()
            finally:
                process.terminate()
                process.wait(timeout=10)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary")
    parser.add_argument("--shots", default="")
    parser.add_argument("--add-relay-only", action="store_true")
    parser.add_argument("--mapping-only", action="store_true")
    parser.add_argument("--accounts-only", action="store_true")
    parser.add_argument("--plugin-login-only", action="store_true")
    parser.add_argument("--plugin-market-only", action="store_true")
    parser.add_argument("--plugin-sources-only", action="store_true")
    parser.add_argument("--relay-status-only", action="store_true")
    parser.add_argument("--route-preview-only", action="store_true")
    parser.add_argument("--harness-config-only", action="store_true")
    parser.add_argument("--model-prices-only", action="store_true")
    args = parser.parse_args()
    shots = args.shots
    if shots:
        os.makedirs(shots, exist_ok=True)

    if args.accounts_only:
        title = {"en": "WorkBuddy", "zh": "WorkBuddy"}
        CONFIG["plugin_pages"] = [{"id": "workbuddy-provider", "title": title, "management": True}]
        PLUGINS["plugins"] = [{"id": "workbuddy-provider", "enabled": True, "login": "oauth2_pkce",
                              "login_provider": "workbuddy-provider",
                              "providers": [{"id": "workbuddy-ai"}],
                              "ui": {"page": True, "management": True, "title": title}}]
    if args.route_preview_only:
        CONFIG["config"]["routes"] = [{"model": "deepseek-flash", "policy": "round_robin",
                                       "targets": [{"provider": "primary", "model": "gpt-4o"},
                                                   {"provider": "backup", "model": "gpt-4o"}]}]
    mock = Mock()
    if args.harness_config_only:
        mock.models = ["wild-*", "gpt-4o", "other/model", "gpt-4o"]
    if args.model_prices_only:
        CONFIG["config"]["providers"][0]["model_prices"] = {
            "openai/gpt-4.1": {"price_in_per_million": 1.1, "price_out_per_million": 3.2}}
    server = ThreadingHTTPServer(("127.0.0.1", 0), type("H", (BaseHTTPRequestHandler,), {
        "do_GET": lambda self: mock.handle(self),
        "do_PUT": lambda self: mock.handle(self),
        "do_POST": lambda self: mock.handle(self),
        "log_message": lambda self, *a: None,
    }))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    port = server.server_port

    display_process, display = start_display()
    if not any(value for name, value in vars(args).items() if name.endswith("_only")):
        try:
            verify_first_key(args.binary, display)
        except BaseException:
            if display_process:
                display_process.terminate()
                display_process.wait(timeout=5)
            server.shutdown()
            raise
    state_dir = tempfile.TemporaryDirectory(prefix="gale-ui-e2e-")
    lang = "en" if args.harness_config_only else "zh"
    env = window_env(display, lang, state_dir.name)
    harness_dir = tempfile.TemporaryDirectory(prefix="gale-harness-e2e-") if args.harness_config_only else None
    original_models = '{"providers":{"existing":{"models":[{"id":"keep-me"}]}}}\n'
    if harness_dir:
        env["PI_CODING_AGENT_DIR"] = harness_dir.name
        env["CODEX_HOME"] = env["CLAUDE_CONFIG_DIR"] = harness_dir.name
        env["OPENCODE_CONFIG"] = str(Path(harness_dir.name) / "opencode.json")
        models_path = Path(harness_dir.name) / "models.json"
        models_path.write_text(original_models)
    if args.harness_config_only or args.model_prices_only:
        catalog = Path(state_dir.name) / "catalog.json"
        catalog.write_text(json.dumps({"openai": {"models": {"gpt-4.1": {"cost": {"input": 2, "output": 8}}, "gpt-4o": {
            "name": "GPT-4o", "limit": {"context": 128000, "output": 16384},
            "modalities": {"input": ["text", "image"]}, "cost": {"input": 2.5, "output": 10}}}}}))
        env["GALE_MODELS_DEV_FILE"] = str(catalog)
    window = subprocess.Popen([args.binary, "--port", str(port)], env=env,
                              stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    try:
        # 1. An unauthenticated gateway is answered with a key prompt, not a
        #    blank table, and the window asks for nothing else.
        first = mock.wait_for(lambda r: r["path"] == "/__gale/status", timeout=25.0, what="status")
        assert first["auth"] == "", "the first read must carry no key"
        x11 = X11(display)
        time.sleep(1.5)
        if shots:
            screenshot(display, os.path.join(shots, "01-auth-required.png"))

        # 2. Typing the key and pressing Connect re-reads with the key, and the
        #    key is never sent anywhere else.
        print(f"window at {x11.origin}")
        connect_mark = len(mock.requests)
        x11.click(580, 408)          # the key field
        x11.type(mock.key)
        settle(display, quiet=0.35, timeout=5.0)
        if shots:
            screenshot(display, os.path.join(shots, "02-key-entered.png"))
        before_connect = frame_value(display)
        x11.click(580, 452)          # Connect
        authed = mock.wait_for(lambda r: r["auth"] == f"Bearer {mock.key}",
                               after=connect_mark, what="authorized read")
        assert authed["path"] == "/__gale/status", authed["path"]
        models = mock.wait_for(lambda r: r["path"] == "/v1/models",
                               after=connect_mark, what="model catalog")
        assert models["auth"] == authed["auth"], "the model read carries the gateway key"
        mock.wait_for(lambda r: r["path"] == "/__gale/config",
                      after=connect_mark, what="initial overview config")
        wait_frame_change(display, before_connect)
        deadline = time.monotonic() + 20.0
        while time.monotonic() < deadline and badge_color(display) not in BADGE_OK:
            time.sleep(0.2)
        assert badge_color(display) in BADGE_OK, (
            f"connecting never replaced key prompt with online overview badge; "
            f"saw {badge_color(display)}"
        )
        settle(display)
        assert_no_fallback_paint(display, "simple overview")
        if shots:
            screenshot(display, os.path.join(shots, "03-overview.png"))
        if args.accounts_only:
            navigate(x11, display, mock, 362, "/__gale/plugins/workbuddy-provider/accounts")
            settle(display)
            if shots:
                screenshot(display, os.path.join(shots, "accounts.png"))
            assert not any(r["path"].endswith("/login/start") for r in mock.requests)
            mock.polls = 0
            mark = len(mock.requests)
            signed = press(x11, display, mock, 850, 118,
                           lambda r: r["path"].endswith("/login/start"), "new account login")
            assert json.loads(signed["body"]) == {"provider": "workbuddy-provider"}
            assert not any(r["path"].endswith("/accounts") and r["method"] == "POST"
                           for r in mock.requests[mark:]), "a pending login must not create a relay"
            mock.wait_for(lambda r: r["path"].endswith("/accounts") and r["method"] == "GET",
                          after=mark, timeout=30, what="account refresh after authorization")
            assert mock.polls >= 2
            settle(display)
            for x, y, action, model in [(350, 233, "remove_model", "global:deepseek-v4.1-flash"),
                                        (494, 233, "add_model", "global:model-b"),
                                        (765, 192, "refresh", "")]:
                changed = press(x11, display, mock, x, y,
                                lambda r: r["method"] == "POST" and r["path"].endswith("/accounts"), action)
                expected = {"action": action, "id": "wb-one"}
                if model:
                    expected["model"] = model
                assert json.loads(changed["body"]) == expected, changed
                settle(display)
            print("PASS: login-first provisioning, model removal, addition and refresh")
            return
        if args.model_prices_only:
            navigate(x11, display, mock, 182, "/__gale/config")
            settle(display)
            before = frame_value(display, region=TITLE_REGION)
            x11.click(388, 406)  # Edit the first relay.
            wait_frame_change(display, before, region=TITLE_REGION)
            settle(display)
            fields = (40, 211, 240, 99)
            before = frame_value(display, region=fields)
            x11.click(142, 160)  # Models & pricing.
            wait_frame_change(display, before, region=fields)
            settle(display)
            if shots:
                screenshot(display, os.path.join(shots, "prices-before.png"))
            mark = len(mock.requests)
            rows = (39, 451, 520, 137)
            before = frame_value(display, region=rows)
            x11.click(818, 424)  # Fill missing from models.dev.
            wait_frame_change(display, before, region=rows)
            settle(display)
            x11.mouse_wheel(500, 510, 12)
            settle(display)
            if shots:
                screenshot(display, os.path.join(shots, "prices-draft.png"))
            assert all(r["method"] == "GET" for r in mock.requests[mark:]), "autofill must only edit the draft"
            saved = press(x11, display, mock, 851, 638, lambda r: r["method"] == "PUT", "save model prices")
            primary = json.loads(saved["body"])["config"]["providers"][0]
            assert primary["model_prices"] == {
                "openai/gpt-4.1": {"price_in_per_million": 1.1, "price_out_per_million": 3.2},
                "gpt-4o": {"price_in_per_million": 2.5, "price_out_per_million": 10},
            }, primary.get("model_prices")
            print("PASS: models.dev draft fills only missing prices and preserves relay overrides")
            return
        if args.harness_config_only:
            # The overview can repaint while the dialog is opening. Only the
            # dimmed title confirms the dialog, not a traffic chart refresh.
            before = frame_value(display, region=TITLE_REGION)
            for _ in range(3):
                x11.click(555, 236)
                deadline = time.monotonic() + 5
                while frame_value(display, region=TITLE_REGION) > before - 200 and time.monotonic() < deadline:
                    time.sleep(0.2)
                if frame_value(display, region=TITLE_REGION) <= before - 200:
                    break
            else:
                raise AssertionError("client configuration dialog did not open")
            settle(display)
            if shots:
                screenshot(display, os.path.join(shots, "harness-config.png"))
            x11.click(316, 375)  # Open the model picker and choose the second concrete ID.
            settle(display)
            if shots:
                screenshot(display, os.path.join(shots, "harness-picker.png"))
            x11.click(180, 447)
            settle(display)
            assert models_path.read_text() == original_models
            mark = len(mock.requests)

            def verify_merge(check_y, apply_y, expected, name):
                original = models_path.read_bytes()
                backups = set(models_path.parent.glob("models.json.gale-backup-*"))
                press(x11, display, mock, 742, check_y,
                      lambda r: r["path"] == "/__gale/config" and r["method"] == "GET", "harness preview")
                assert models_path.read_bytes() == original
                if shots:
                    screenshot(display, os.path.join(shots, name + "-preview.png"))
                # The preview expands the centered dialog and moves the footer down.
                for _ in range(3):
                    x11.click(853, apply_y)
                    deadline = time.monotonic() + 5.0
                    while models_path.read_bytes() == original and time.monotonic() < deadline:
                        time.sleep(0.2)
                    if models_path.read_bytes() != original:
                        break
                assert models_path.read_bytes() != original, "Apply to file never updated models.json"
                updated = json.loads(models_path.read_bytes())
                assert updated["providers"]["existing"]["models"][0]["id"] == "keep-me"
                gale = updated["providers"]["gale"]
                assert gale["baseUrl"] == f"http://127.0.0.1:{port}/v1", gale
                assert [m["id"] for m in gale["models"]] == expected, gale
                assert gale["apiKey"] == "$GALE_API_KEY"
                new_backups = set(models_path.parent.glob("models.json.gale-backup-*")) - backups
                assert len(new_backups) == 1 and new_backups.pop().read_bytes() == original
                settle(display)
                if shots:
                    screenshot(display, os.path.join(shots, name + "-saved.png"))

            verify_merge(516, 619, ["other/model"], "harness")
            single = models_path.read_bytes()
            x11.click(710, 294)  # Autofill from models.dev (offline fixture).
            settle(display)
            x11.click(788, 374)  # Autofill clears the save message and recenters the dialog.
            settle(display)
            verify_merge(512, 615, ["other/model", "gpt-4o"], "harness-batch")
            batch = models_path.read_bytes()
            models = json.loads(batch)["providers"]["gale"]["models"]
            assert models[0]["contextWindow"] == 32000, "unmatched model changed"
            assert models[1]["contextWindow"] == 128000 and models[1]["maxTokens"] == 16384, models
            assert models[1]["cost"]["input"] == 2.5 and "image" in models[1]["input"]
            press(x11, display, mock, 164, 527,
                  lambda r: r["path"] == "/__gale/config" and r["method"] == "GET", "restore preview")
            assert models_path.read_bytes() == batch
            if shots:
                screenshot(display, os.path.join(shots, "harness-restore.png"))
            x11.click(830, 522)  # Confirm restore
            settle(display)
            assert models_path.read_bytes() == single, "restore did not load the latest snapshot"
            assert any(p.read_bytes() == batch for p in models_path.parent.glob("models.json.gale-backup-*"))
            assert all(r["method"] == "GET" for r in mock.requests[mark:])
            print("PASS: desktop single model, batch import and reversible restore")
            return
        if args.route_preview_only:
            navigate(x11, display, mock, 218, "/__gale/config")
            settle(display)
            if shots:
                screenshot(display, os.path.join(shots, "route-preview-before.png"))
            mark = len(mock.requests)
            request = press(x11, display, mock, 448, 433,
                            lambda r: r["path"] == "/__gale/explain?model=deepseek-flash",
                            "route preview")
            assert request["method"] == "GET" and request["auth"] == f"Bearer {mock.key}"
            assert all(r["method"] == "GET" for r in mock.requests[mark:])
            x11.mouse_wheel(720, 650, 6)
            settle(display)
            assert_no_fallback_paint(display, "route preview")
            if shots:
                screenshot(display, os.path.join(shots, "route-preview.png"))
            print("PASS: authenticated read-only route preview")
            return
        if args.relay_status_only:
            verify_relay_login_status(x11, display, mock, shots)
            return
        if args.plugin_market_only:
            verify_lazy_market(x11, display, mock, shots)
            return
        if args.plugin_login_only:
            verify_plugin_login(x11, display, mock, shots)
            return
        if args.plugin_sources_only:
            verify_plugin_sources(x11, display, mock)
            return
        if args.add_relay_only:
            verify_relay_creation(x11, display, mock, shots)
            return
        if args.mapping_only:
            verify_mapping(x11, display, mock, shots, "Primary")
            print("PASS: automatic route preview, selection and save")
            return
        scroll_base = frame_value(display)
        x11.mouse_wheel(500, 450, 20)
        wait_frame_change(display, scroll_base)
        settle(display)
        press(x11, display, mock, 853, 602,
              lambda r: r["path"] == "/__gale/config", "manage routes from model card")
        navigate(x11, display, mock, 146, "/__gale/status")
        before_details = frame_value(display)
        x11.click(860, 115)          # Full monitoring segmented toggle
        wait_frame_change(display, before_details)
        settle(display)
        lower_base = frame_value(display)
        x11.mouse_wheel(500, 450, 34)
        wait_frame_change(display, lower_base)
        settle(display)
        assert_no_fallback_paint(display, "overview scrolled down")
        if shots:
            screenshot(display, os.path.join(shots, "03b-overview-lower.png"))
        top_base = frame_value(display)
        x11.mouse_wheel(500, 450, 46, down=False)
        wait_frame_change(display, top_base)
        settle(display)
        if shots:
            screenshot(display, os.path.join(shots, "03-overview-full.png"))

        # 3. The provider page, its edit dialog, and a save that must not carry
        #    a secret. The dialog is opened by clicking, so this also proves the
        #    page rendered the rows it parsed.
        prov_mark = len(mock.requests)
        navigate(x11, display, mock, 182, "/__gale/config")
        providers = mock.wait_for(lambda r: r["path"] == "/__gale/config",
                                  after=prov_mark, what="provider read")
        assert providers["auth"] == f"Bearer {mock.key}", "a read after connect carries the key"
        settle(display)
        if shots:
            screenshot(display, os.path.join(shots, "04-providers.png"))

        before_edit = frame_value(display)
        x11.click(388, 406)          # Edit on the first provider
        deadline = time.monotonic() + 15.0
        while abs(frame_value(display) - before_edit) < 200.0 and time.monotonic() < deadline:
            time.sleep(0.2)
        settle(display)
        if shots:
            screenshot(display, os.path.join(shots, "05-edit-dialog.png"))
        x11.click(400, 277)          # the name field
        time.sleep(0.4)
        x11.key("End")               # clear from the end: a click may land mid-word
        for _ in range(32):
            x11.key("BackSpace")
        time.sleep(0.4)
        x11.type("Renamed")
        time.sleep(0.5)
        if shots:
            screenshot(display, os.path.join(shots, "06-name-typed.png"))
        before_save = frame_value(display)
        save_mark = len(mock.requests)
        saved = press(x11, display, mock, 851, 638,
                      lambda r: r["method"] == "PUT", "config save")
        saved_index = mock.requests.index(saved, save_mark)
        deadline = time.monotonic() + 15.0
        while abs(frame_value(display) - before_save) < 200.0 and time.monotonic() < deadline:
            time.sleep(0.2)
        settle(display)

        # The save refreshes the provider page. Navigate only after that read,
        # or the provider dialog is still closing when the next click lands.
        mock.wait_for(lambda r: r["method"] == "GET"
                      and r["path"] == "/__gale/config",
                      after=saved_index, what="post-save provider refresh")
        settle(display)
        body = json.loads(saved["body"])
        assert "config" in body, body.keys()
        providers_out = body["config"]["providers"]
        assert len(providers_out) == 2, len(providers_out)
        renamed, untouched = providers_out
        assert renamed["id"] == "primary", "a rename must not change the id"
        assert renamed["name"] == "Renamed", renamed["name"]
        assert renamed["api_key"] == "", "a save must not invent a key"
        assert "api_key_clear" not in renamed, "a rename must not clear the stored key"
        assert untouched["api_key"] == "${BACKUP_KEY}", "an env reference stays verbatim"
        assert untouched["id"] == "backup"
        assert body["config"]["server"]["api_key"] == "", "the server key is untouched"
        assert renamed["models"] == CONFIG["config"]["providers"][0]["models"], "models survive"
        if shots:
            screenshot(display, os.path.join(shots, "07-saved.png"))

        # 4. Cancel writes nothing. The dialog is opened again and dismissed
        #    the other way, so "Cancel" is proven by the absence of a request
        #    rather than by the dialog disappearing.
        # The save in step 3 refreshes the page, and a refresh is a read. What
        # Cancel must not do is write, so the count that matters is the writes.
        writes = lambda: [r for r in mock.requests if r["method"] != "GET"]
        before = len(writes())
        before_reopen = frame_value(display)
        x11.click(388, 406)          # Edit
        deadline = time.monotonic() + 15.0
        while abs(frame_value(display) - before_reopen) < 200.0 and time.monotonic() < deadline:
            time.sleep(0.2)
        settle(display)
        modal_open = frame_value(display)
        x11.click(769, 638)          # Cancel
        deadline = time.monotonic() + 15.0
        while abs(frame_value(display) - modal_open) < 200:
            if time.monotonic() >= deadline:
                raise AssertionError("edit dialog did not close on cancel")
            time.sleep(0.2)
        settle(display)
        time.sleep(0.5)
        assert len(writes()) == before, \
            f"cancel must not write: {[r['path'] for r in writes()[before:]]}"

        # 5. The automatic mapping: preview, drop one proposal, apply. The
        #    routes that reach the gateway must name the relay's own model id,
        #    and the secrets must be exactly what the read returned.
        mapped = verify_mapping(x11, display, mock, shots, "Renamed")

        # 6. Logs: the page asks for a window of entries, and typing a query
        #    filters what is on screen. A filter is a view concern, so the only
        #    request it may make is the one that opened the page.
        navigate(x11, display, mock, 254, "/__gale/logs?since=0&limit=80")
        log_rows = (249, 320, 657, 168)  # Exclude the search field and filter controls.
        before_typing = frame_value(display, region=log_rows)
        writes_before = len(writes())
        x11.click(400, 156)          # the search field
        x11.type("gpt-4o")
        wait_frame_change(display, before_typing, region=log_rows)
        settle(display, quiet=1.5)
        assert len(writes()) == writes_before, \
            f"filtering must not write: {[r['path'] for r in writes()[writes_before:]]}"
        if shots:
            screenshot(display, os.path.join(shots, "10-logs-filtered.png"))

        # Clear the query so the error chip can show the failed fixture request.
        filtered = frame_value(display, region=log_rows)
        x11.click(860, 285)          # 重置筛选 / reset filters
        wait_frame_change(display, filtered, region=log_rows)
        settle(display, quiet=1.5)
        before_chip = frame_value(display, region=log_rows)
        x11.click(492, 183)          # 错误 / errors
        wait_frame_change(display, before_chip, region=log_rows)
        settle(display, quiet=1.5)
        assert len(writes()) == writes_before, "outcome filtering must not write"
        if shots:
            screenshot(display, os.path.join(shots, "11-logs-errors.png"))

        verify_plugin_login(x11, display, mock, shots)

        # 9. Installing from the market is one POST naming the entry.
        # The tab strip is repainted after the login dialog closes, and a click
        # that lands during that repaint is swallowed. Retry until the pixels
        # show the market list, which is what the install button needs.
        # Wait for the market request on first selection, then for the install
        # POST to confirm that the list and its action have both appeared.
        press(x11, display, mock, 381, 154,
              lambda r: r["path"] == "/__gale/plugins/market", "market tab read")
        installed = None
        for _ in range(3):
            settle(display)
            before_market = frame_value(display)
            x11.click(381, 154)      # Discover Market
            try:
                wait_frame_change(display, before_market, timeout=6.0)
            except AssertionError:
                pass
            settle(display)
            if shots:
                screenshot(display, os.path.join(shots, "13d-market.png"))
            start = len(mock.requests)
            x11.click(855, 443)      # Install on the first market row
            deadline = time.time() + 5.0
            while time.time() < deadline and installed is None:
                for request in list(mock.requests[start:]):
                    if request["path"].endswith("/plugins/market/install"):
                        installed = request
                        break
                time.sleep(0.1)
            if installed is not None:
                break
        assert installed is not None, "the market tab never reached the install button"
        settle(display)
        assert json.loads(installed["body"])["id"] == "model-map", installed["body"]
        install_index = mock.index_of(lambda r: r["path"].endswith("/plugins/market/install"))
        mock.wait_for(lambda r: r["method"] == "GET"
                      and r["path"] == "/__gale/plugins/market",
                      after=install_index + 1, what="installed market refresh")
        settle(display)

        # 10. The enable switch writes {id, enabled} and nothing else, so it
        #     cannot overwrite options this window does not edit.
        # The market refresh above repaints the list, so `wait_frame_change`
        # accepted a frame that had changed for that reason while the tab click
        # was still swallowed — and the switch click then landed on a market row
        # that has no switch. Retry the tab switch and the switch click as a
        # pair: the toggle POST only exists on the Installed tab, so it is the
        # honest signal that both landed.
        toggled = None
        for _ in range(3):
            settle(display)
            x11.click(294, 154)      # Installed
            settle(display)
            if shots:
                screenshot(display, os.path.join(shots, "13e-installed.png"))
            start = len(mock.requests)
            x11.click(661, 266)      # the enable switch on the first row
            deadline = time.time() + 5.0
            while time.time() < deadline and toggled is None:
                for request in list(mock.requests[start:]):
                    if request["method"] == "POST" and request["path"] == "/__gale/plugins":
                        toggled = request
                        break
                time.sleep(0.1)
            if toggled is not None:
                break
        assert toggled is not None, "the Installed tab never reached the enable switch"
        toggle_body = json.loads(toggled["body"])
        assert set(toggle_body) == {"id", "enabled"}, toggle_body
        assert toggle_body["id"] == "claude-code", toggle_body
        assert toggle_body["enabled"] is False, "a switch that was on must send off"

        # 11. Removing is its own request, and it is not a config write.
        settle(display)
        # The toggle above reloads the list, so the row can still be re-laying
        # out when this click lands. Retry until the confirm dialog paints
        # rather than assuming the first pixel still holds the button.
        # A modal dims the whole window, which moves the frame fingerprint far
        # more than the row re-layout the toggle above triggers. Waiting for
        # "any change" broke early on that re-layout, so the confirm click then
        # landed on a page with no dialog on it.
        # A modal's dimming is permanent, a row re-layout is not. The first
        # delta over the threshold can be either, so it only counts once the
        # frame has settled and the delta is *still* there; without that check
        # this loop accepted a repaint as a dialog and then clicked a confirm
        # button that was not on screen.
        opened = False
        for attempt in range(3):
            before_remove = frame_value(display)
            x11.click(871, 266)
            deadline = time.time() + 8.0
            while time.time() < deadline:
                if abs(frame_value(display) - before_remove) > 200.0:
                    break
                time.sleep(0.3)
            settle(display)
            if abs(frame_value(display) - before_remove) > 200.0:
                opened = True
                break
        assert opened, "the remove confirmation never opened"
        time.sleep(0.4)
        if shots:
            screenshot(display, os.path.join(shots, "13e-plugin-remove.png"))
        removed = press(x11, display, mock, 862, 404,
                        lambda r: r["path"].endswith("/plugins/remove"), "plugin remove")
        assert json.loads(removed["body"])["id"] == "claude-code", removed["body"]

        # 12. Settings are edited as a draft and written by one save. Typing
        #     alone must not reach the gateway, and the document that is written
        #     keeps every secret reference exactly as it was read.
        settings_mark = len(mock.requests)
        settings_before = frame_value(display)
        navigate(x11, display, mock, 326, "/__gale/status")  # A plugin refresh also reads config.
        mock.wait_for(lambda r: r["path"] == "/__gale/status",
                      after=settings_mark, what="settings status read")
        wait_frame_change(display, settings_before)
        settle(display)
        x11.mouse_wheel(750, 450, 26)
        settle(display)
        if shots:
            screenshot(display, os.path.join(shots, "14-settings.png"))

        # A switch has no partial state to type into, so it saves at once and
        # proves the write path end to end: the document that reaches the
        # gateway keeps the secrets it was read with and only the flag moved.
        switch_index = len(mock.requests)
        toggled = press(x11, display, mock, 850, 599,
                        lambda r: r["method"] == "PUT", "settings save")
        document = json.loads(toggled["body"])["config"]
        assert document["server"]["reload_on_change"] is True, \
            document["server"]["reload_on_change"]
        assert document["server"]["api_key"] == "", "the admin key is never invented"
        assert "api_key_clear" not in document["server"], "saving must not clear the key"
        assert document["providers"][1]["api_key"] == "${BACKUP_KEY}", \
            "an env reference survives a settings save"
        assert document["routes"] == mapped["routes"], "saving settings keeps the routes"
        mock.wait_for(lambda r: r["method"] == "GET"
                      and r["path"] == "/__gale/status",
                      after=switch_index, what="settings save refresh")
        settle(display)
        x11.mouse_wheel(750, 450, 30)
        settle(display)
        if shots:
            screenshot(display, os.path.join(shots, "15-settings-saved.png"))

        # A text row accumulates a draft instead: typing marks the page as
        # unsaved, and Discard drops it without a request. The exact characters
        # that land are not the point — the badge and the absent write are.
        writes_before_draft = len(writes())
        draft_before = frame_mean(display)
        x11.click(600, 518)          # the port field
        time.sleep(0.6)
        x11.type("9")
        time.sleep(1.0)
        settle(display)
        assert frame_mean(display) != draft_before, "typing a setting must mark it unsaved"
        if shots:
            screenshot(display, os.path.join(shots, "16-settings-draft.png"))
        x11.click(795, 684)          # 放弃 / discard
        settle(display)
        time.sleep(0.4)
        assert len(writes()) == writes_before_draft, \
            f"discard must not write: {[r['path'] for r in writes()[writes_before_draft:]]}"

        # Scrolling the settings page must also render cleanly without GTK fallback.
        settings_scroll_base = frame_value(display)
        x11.mouse_wheel(750, 450, 26, down=False)
        wait_frame_change(display, settings_scroll_base)
        settle(display)
        assert_no_fallback_paint(display, "settings scrolled up")
        x11.mouse_wheel(750, 450, 26)
        settle(display)

        # 13. The window is still alive: closing it is the operator's decision,
        #    and nothing here restarts or stops a gateway.
        assert window.poll() is None, f"window exited: {window.returncode}"

        # Both runtime themes must reach every page, not just the sidebar.
        for theme in ("light", "dark"):
            if theme == "dark":
                light_mean = frame_value(display)
                for _ in range(3):
                    x11.click(34, 706)
                    deadline = time.monotonic() + 10.0
                    while frame_value(display) >= light_mean * 0.7 and time.monotonic() < deadline:
                        time.sleep(0.3)
                    if frame_value(display) < light_mean * 0.7:
                        break
                settle(display)
                assert frame_value(display) < light_mean * 0.7, "dark theme did not repaint"
            for name, y, endpoint in (
                ("overview", 146, "/__gale/status"),
                ("providers", 182, "/__gale/config"),
                ("routes", 218, "/__gale/config"),
                ("logs", 254, "/__gale/logs"),
                ("plugins", 290, "/__gale/plugins"),
                ("settings", 326, "/__gale/config"),
            ):
                mark = len(mock.requests)
                before = title_pixels(display)
                x11.click(60, y)
                mock.wait_for(lambda r: r["path"].startswith(endpoint),
                              after=mark, what=f"{theme} {name}")
                if name == "settings":
                    mock.wait_for(lambda r: r["path"] == "/__gale/status",
                                  after=mark, what=f"{theme} {name} status")
                deadline = time.monotonic() + 30.0
                while title_pixels(display) == before:
                    assert time.monotonic() < deadline, f"{theme} {name} title did not repaint"
                    time.sleep(0.12)
                settle(display, quiet=1.5)
                assert_no_fallback_paint(display, f"{theme} {name}")
                if shots:
                    screenshot(display, os.path.join(shots, f"theme-{theme}-{name}.png"))
            # The modal dims the fixed heading; measure that region, not the whole window.
            before_dialog = frame_value(display, region=TITLE_REGION)
            x11.click(798, 41)
            deadline = time.monotonic() + 20
            while frame_value(display, region=TITLE_REGION) > before_dialog - 200:
                if time.monotonic() >= deadline:
                    raise AssertionError(f"{theme} config dialog did not paint")
                time.sleep(0.3)
            settle(display)
            assert_no_fallback_paint(display, f"{theme} config dialog")
            if shots:
                screenshot(display, os.path.join(shots, f"theme-{theme}-dialog.png"))
            for _ in range(3):
                x11.click(782, 555)              # Explicit Cancel; Escape does not close this dialog
                deadline = time.monotonic() + 6.0
                while abs(frame_value(display, region=TITLE_REGION) - before_dialog) > 200 \
                        and time.monotonic() < deadline:
                    time.sleep(0.2)
                if abs(frame_value(display, region=TITLE_REGION) - before_dialog) <= 200:
                    break
            assert abs(frame_value(display, region=TITLE_REGION) - before_dialog) <= 200, \
                f"{theme} config dialog did not close"
            settle(display)

        # 14. A gateway that stops answering is reported, not silently blank —
        # and the sidebar card says so too. A card reading "Online" beside a
        # page reading "Gateway unavailable" is the one thing that makes this
        # card worse than no card, so the badge is asserted on its own pixels.
        server.shutdown()
        time.sleep(0.5)
        before_error = frame_mean(display)
        x11.click(877, 42)           # 刷新 / refresh
        # The error state is painted after the request fails, and a software
        # Xwayland takes seconds to repaint. A fixed sleep raced it: the frame
        # had changed by 3.0s and not by 2.0s. Wait for the change, bounded.
        deadline = time.time() + 20.0
        while time.time() < deadline and frame_mean(display) == before_error:
            time.sleep(0.3)
        assert frame_mean(display) != before_error, "a dead gateway must change the page"
        # The badge repaints on the same read that produced the error page, but
        # the screenshot above can still catch the frame before it lands.
        deadline = time.time() + 20.0
        while time.time() < deadline and badge_color(display) not in BADGE_ERROR:
            time.sleep(0.4)
        assert badge_color(display) in BADGE_ERROR, (
            f"an unreachable gateway must turn the sidebar badge red, "
            f"saw {badge_color(display)}")
        assert window.poll() is None, "an unreachable gateway must not close the window"
        if shots:
            screenshot(display, os.path.join(shots, "17-gateway-down.png"))

        print(f"PASS: auth prompt, key connect, full overview, provider rename, cancel, "
              f"mapping apply, logs filter, plugin login complete and cancel, market install, "
              f"plugin toggle and remove, settings draft save, dead-gateway error "
              f"({len(mock.requests)} requests)")
    except AssertionError:
        if shots and window.poll() is None:
            try:
                screenshot(display, os.path.join(shots, "failure.png"))
            except (OSError, subprocess.SubprocessError):
                pass
        raise
    finally:
        window.terminate()
        try:
            window.wait(timeout=5)
        except subprocess.TimeoutExpired:
            window.kill()
            window.wait(timeout=5)
        server.shutdown()
        if harness_dir:
            harness_dir.cleanup()
        state_dir.cleanup()
        if display_process:
            display_process.kill()
            display_process.wait(timeout=5)


if __name__ == "__main__":
    main()
