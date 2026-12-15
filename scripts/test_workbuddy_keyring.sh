#!/bin/bash
# Exercise libsecret against a disposable login keyring, never the user's bus.
set -eu
: "${1:?expected path to test_plugin_login}"
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
env -i PATH=/usr/bin:/bin HOME="$root" XDG_RUNTIME_DIR="$root" \
    XDG_DATA_HOME="$root/data" XDG_CONFIG_HOME="$root/config" GALE_TEST_KEYRING="$root" \
    dbus-run-session -- bash -euc '
        printf test-only | gnome-keyring-daemon --unlock --components=secrets \
            --control-directory="$HOME/keyring" >/dev/null
        printf test-only | secret-tool store --label=fixture gale-fixture login
        test "$(secret-tool lookup gale-fixture login)" = test-only
        secret-tool clear gale-fixture login
        "$@"
    ' bash "$@"
