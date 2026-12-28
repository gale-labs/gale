#!/usr/bin/env bash
set -euo pipefail

REPO="gale-labs/gale"
PREFIX="/usr/local"
VERSION="latest"
FROM=""
INSTALL_SERVICE=0
INSTALL_DESKTOP=1
UNINSTALL=0
ASSUME_YES=0

usage() {
    cat <<'EOF'
Install gale on Linux x86_64 or macOS arm64.

Linux installs the desktop app and the CLI together: the desktop app is the
form most people want, and the CLI alone has no window. The app goes into
PREFIX/lib/gale and a menu entry is written for the invoking user.

Options:
  --prefix DIR     Install into DIR (default /usr/local)
  --version TAG    Install a release tag (default: latest)
  --from PATH      Install this local binary instead of downloading one
  --cli-only       Skip the desktop app; install the bare CLI binary
  --service        Install and enable the systemd unit (implies --cli-only)
  --uninstall      Remove the installed files and systemd unit
  -y, --yes        Do not ask before installing the service
  -h, --help       Show this message
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --prefix) PREFIX="${2:?--prefix needs a directory}"; shift 2 ;;
        --version) VERSION="${2:?--version needs a tag}"; shift 2 ;;
        --from) FROM="${2:?--from needs a path}"; shift 2 ;;
        --cli-only) INSTALL_DESKTOP=0; shift ;;
        --service) INSTALL_SERVICE=1; INSTALL_DESKTOP=0; shift ;;
        --uninstall) UNINSTALL=1; shift ;;
        -y|--yes) ASSUME_YES=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

die() { echo "error: $*" >&2; exit 1; }
note() { printf '  %s\n' "$*"; }
need_root() {
    [ "$(id -u)" -eq 0 ] || die "$1 needs root; use sudo or choose --prefix ~/.local"
}

BIN_DIR="${PREFIX}/bin"
TARGET="${BIN_DIR}/gale"
APP_DIR="${PREFIX}/lib/gale"
MENU_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
MENU_ENTRY="$MENU_DIR/gale.desktop"
UNIT_PATH="/etc/systemd/system/gale.service"
STATE_DIR="/var/lib/gale"
CONFIG_DIR="/etc/gale"
OS="$(uname -s)"
VERSION_REF="main"
if [ "$VERSION" != "latest" ]; then
    VERSION_REF="v${VERSION#v}"
fi

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        shasum -a 256 "$1" | awk '{print $1}'
    fi
}

if [ "$UNINSTALL" -eq 1 ]; then
    # Same writability test the install path uses: a --prefix under $HOME needs
    # no root to remove, and asking for sudo anyway is the friction this avoids.
    parent="$PREFIX"
    while [ ! -d "$parent" ] && [ "$parent" != "/" ]; do
        parent="$(dirname "$parent")"
    done
    if [ ! -w "$PREFIX" ] 2>/dev/null && [ ! -w "$parent" ] 2>/dev/null; then
        need_root "--uninstall"
    fi
    if [ "$(id -u)" -eq 0 ] && command -v systemctl >/dev/null 2>&1; then
        systemctl disable --now gale 2>/dev/null || true
        systemctl daemon-reload 2>/dev/null || true
    fi
    rm -f "$UNIT_PATH" "$TARGET" "$MENU_ENTRY"
    rm -rf "$APP_DIR"
    note "files removed; configuration and state are kept"
    exit 0
fi

check_cli_target() {
    if [ -L "$TARGET" ] || { [ -e "$TARGET" ] && [ ! -f "$TARGET" ]; }; then
        die "refusing to replace non-regular CLI destination $TARGET"
    fi
}

check_app_target() {
    if [ -L "$APP_DIR" ] || { [ -e "$APP_DIR" ] && [ ! -d "$APP_DIR" ]; }; then
        die "refusing to replace non-directory desktop app destination $APP_DIR"
    fi
}

move_replace() {
    if [ "$OS" = "Linux" ]; then
        mv -Tf "$1" "$2"
    else
        mv -f "$1" "$2"
    fi
}

TMP_DIR="$(mktemp -d)"
APP_STAGING=""
APP_BACKUP=""
BIN_STAGING=""
BIN_BACKUP=""
TXN_DIR=""
TXN_ACTIVE=0

restore_txn_dir() {
    txn="$1"
    [ -d "$txn" ] || return 0
    if [ -f "$txn/committed" ]; then
        [ -f "$txn/app_backup" ] && rm -rf "$(cat "$txn/app_backup")" 2>/dev/null || true
        [ -f "$txn/bin_backup" ] && rm -f "$(cat "$txn/bin_backup")" 2>/dev/null || true
        rm -rf "$txn"
        return 0
    fi
    restored=1
    if [ -f "$txn/cli_target" ]; then
        cli_dst="$(cat "$txn/cli_target")"
        had_bin="$(cat "$txn/had_bin" 2>/dev/null || echo 0)"
        bin_bak="$(cat "$txn/bin_backup" 2>/dev/null || true)"
        if [ "$had_bin" -eq 1 ]; then
            if [ -n "$bin_bak" ] && [ -e "$bin_bak" ]; then
                if ! move_replace "$bin_bak" "$cli_dst"; then
                    restored=0
                fi
            elif [ ! -f "$cli_dst" ] || [ -L "$cli_dst" ]; then
                restored=0
            fi
        else
            rm -f "$cli_dst" 2>/dev/null || true
        fi
    fi
    if [ -f "$txn/app_target" ]; then
        app_dst="$(cat "$txn/app_target")"
        had_app="$(cat "$txn/had_app" 2>/dev/null || echo 0)"
        app_bak="$(cat "$txn/app_backup" 2>/dev/null || true)"
        if [ "$had_app" -eq 1 ]; then
            if [ -n "$app_bak" ] && [ -e "$app_bak" ]; then
                if [ -e "$app_dst" ] || [ -L "$app_dst" ]; then
                    rm -rf "$app_dst" 2>/dev/null || true
                fi
                if ! move_replace "$app_bak" "$app_dst"; then
                    restored=0
                fi
            elif [ ! -d "$app_dst" ] || [ -L "$app_dst" ]; then
                restored=0
            fi
        else
            rm -rf "$app_dst" 2>/dev/null || true
        fi
    fi
    if [ "$restored" -eq 1 ]; then
        rm -rf "$txn"
        return 0
    fi
    echo "warning: update rollback left recovery state at $txn" >&2
    return 1
}

cleanup() {
    rc=$?
    trap - EXIT HUP INT TERM
    if [ "$TXN_ACTIVE" -eq 1 ] && [ -n "$TXN_DIR" ]; then
        restore_txn_dir "$TXN_DIR" || true
        TXN_ACTIVE=0
    fi
    rm -rf "$TMP_DIR"
    [ -n "$APP_STAGING" ] && rm -rf "$APP_STAGING" || true
    [ -n "$BIN_STAGING" ] && rm -rf "$BIN_STAGING" || true
    exit "$rc"
}
trap cleanup EXIT HUP INT TERM

# The Linux archive is the unit of distribution: it carries the CLI, the
# desktop app, its private loader/libc closure and the menu-entry template.
# Installing only the CLI binary is the --cli-only path, and it is the one that
# leaves the user without a window.
case "${OS}:$(uname -m)" in
    Linux:x86_64|Linux:amd64) PLATFORM="linux-x86_64" ;;
    Linux:aarch64|Linux:arm64) die "no linux-arm64 release is published; build from source with mcpp" ;;
    Darwin:arm64|Darwin:aarch64) PLATFORM="macos-arm64" ;;
    Darwin:x86_64|Darwin:amd64) die "no macOS x86_64 release is published; use Rosetta on Apple Silicon or build from source" ;;
    *) die "unsupported platform: ${OS} $(uname -m)" ;;
esac

fetch() {
    # A local mirror is a plain directory, not an HTTP origin.
    case "$1" in
        *://*) curl -fL --retry 3 --connect-timeout 15 -o "$2" "$1" ;;
        *) cp "$1" "$2" ;;
    esac
}

verify() {
    # $1 asset path, $2 checksum path. Missing checksum is a warning, not a
    # pass: a release without one is worth noticing, not worth refusing.
    if [ -f "$2" ]; then
        expected="$(awk '{print $1}' "$2")"
        actual="$(sha256_of "$1")"
        [ -n "$expected" ] && [ "$expected" = "$actual" ] || die "checksum mismatch for $1"
        note "checksum verified"
    else
        echo "warning: no checksum was published for $1" >&2
    fi
}

SOURCE_BINARY="$FROM"
ARCHIVE=""
if [ -n "$SOURCE_BINARY" ]; then
    [ -f "$SOURCE_BINARY" ] || die "--from $SOURCE_BINARY is not a file"
    INSTALL_DESKTOP=0
else
    command -v curl >/dev/null 2>&1 || die "curl is required to download a release"
    if [ -n "${GALE_RELEASE_BASE:-}" ]; then
        # A mirror, or a local directory during packaging tests.
        BASE="${GALE_RELEASE_BASE%/}"
    elif [ "$VERSION" = "latest" ]; then
        BASE="https://github.com/${REPO}/releases/latest/download"
    else
        VERSION="${VERSION#v}"
        BASE="https://github.com/${REPO}/releases/download/${VERSION_REF}"
    fi
    if [ "$INSTALL_DESKTOP" -eq 1 ] && [ "$OS" = "Linux" ]; then
        ARCHIVE="$TMP_DIR/package.tar.gz"
        URL="${BASE}/gale-${PLATFORM}.tar.gz"
        echo "Downloading $URL"
        fetch "$URL" "$ARCHIVE" || die "download failed"
        fetch "$URL.sha256" "$ARCHIVE.sha256" 2>/dev/null || true
        verify "$ARCHIVE" "$ARCHIVE.sha256"
        tar -xzf "$ARCHIVE" -C "$TMP_DIR" || die "the archive is not readable"
        PACKAGE_ROOT=""
        pkg_matches=0
        if [ -f "$TMP_DIR/gale-desktop" ] && [ -f "$TMP_DIR/lib/desktop/gale-desktop.bin" ] && [ -f "$TMP_DIR/gale" ]; then
            PACKAGE_ROOT="$TMP_DIR"
            pkg_matches=1
        else
            for candidate in "$TMP_DIR"/*; do
                [ -d "$candidate" ] || continue
                if [ -f "$candidate/gale-desktop" ] && [ -f "$candidate/lib/desktop/gale-desktop.bin" ] && [ -f "$candidate/gale" ]; then
                    PACKAGE_ROOT="$candidate"
                    pkg_matches=$((pkg_matches + 1))
                fi
            done
        fi
        [ "$pkg_matches" -eq 1 ] || die "archive must contain exactly one valid Linux gale package (gale, gale-desktop, lib/desktop/gale-desktop.bin)"
        SOURCE_BINARY="$PACKAGE_ROOT/gale"
    else
        SOURCE_BINARY="$TMP_DIR/gale"
        URL="${BASE}/gale-${PLATFORM}"
        echo "Downloading $URL"
        fetch "$URL" "$SOURCE_BINARY" || die "download failed"
        fetch "$URL.sha256" "$SOURCE_BINARY.sha256" 2>/dev/null || true
        verify "$SOURCE_BINARY" "$SOURCE_BINARY.sha256"
    fi
fi

[ -x "$SOURCE_BINARY" ] || chmod +x "$SOURCE_BINARY"
"$SOURCE_BINARY" --version >/dev/null 2>&1 || die "$SOURCE_BINARY does not run"

parent="$PREFIX"
while [ ! -d "$parent" ] && [ "$parent" != "/" ]; do
    parent="$(dirname "$parent")"
done
if [ ! -w "$PREFIX" ] 2>/dev/null && [ ! -w "$parent" ] 2>/dev/null; then
    need_root "installing into $PREFIX"
fi
mkdir -p "$BIN_DIR"
check_cli_target
if [ "$INSTALL_DESKTOP" -eq 1 ] && [ "$OS" = "Linux" ]; then
    # The whole package moves: the launcher finds its private loader, libc and
    # resources relative to itself, so the desktop binary alone would not run.
    # Stage beside both destinations, verify both executables, and commit under
    # a lock + recovery record so failures or interruptions restore both live paths.
    [ -n "$PACKAGE_ROOT" ] || die "internal: no package root to install from"
    check_app_target
    APP_PARENT="$(dirname "$APP_DIR")"
    mkdir -p "$APP_PARENT"

    LOCK_FILE="${APP_DIR}.update.lock"
    if command -v flock >/dev/null 2>&1; then
        exec 9>"$LOCK_FILE"
        flock 9 || die "cannot acquire install lock $LOCK_FILE"
    fi

    TXN_PATH="${APP_DIR}.txn.d"
    if [ -d "$TXN_PATH" ]; then
        restore_txn_dir "$TXN_PATH" || die "pending update recovery at $TXN_PATH could not complete"
        check_cli_target
        check_app_target
    fi

    APP_STAGING="${APP_DIR}.new.$$"
    APP_BACKUP="${APP_DIR}.bak.$$"
    BIN_STAGING="${TARGET}.new.$$"
    BIN_BACKUP="${TARGET}.bak.$$"
    rm -rf "$APP_STAGING" "$APP_BACKUP" "$BIN_STAGING" "$BIN_BACKUP"
    cp -a "$PACKAGE_ROOT" "$APP_STAGING" || die "cannot stage desktop app into $APP_STAGING"
    chmod +x "$APP_STAGING/gale-desktop" "$APP_STAGING/lib/desktop/gale-desktop.bin" "$APP_STAGING/gale" 2>/dev/null || true
    if [ ! -x "$APP_STAGING/gale-desktop" ] || ! "$APP_STAGING/gale-desktop" --help >/dev/null 2>&1; then
        die "staged desktop app at $APP_STAGING/gale-desktop failed smoke check"
    fi
    install -m 0755 "$SOURCE_BINARY" "$BIN_STAGING" || die "cannot stage CLI binary"
    if ! "$BIN_STAGING" --version >/dev/null 2>&1; then
        die "staged CLI binary at $BIN_STAGING failed smoke check"
    fi

    rm -rf "$TXN_PATH"
    mkdir -p "$TXN_PATH" || die "cannot create recovery directory $TXN_PATH"
    TXN_DIR="$TXN_PATH"
    printf '%s' "$APP_DIR" > "$TXN_DIR/app_target"
    printf '%s' "$APP_BACKUP" > "$TXN_DIR/app_backup"
    printf '%s' "$TARGET" > "$TXN_DIR/cli_target"
    printf '%s' "$BIN_BACKUP" > "$TXN_DIR/cli_backup"

    had_existing=0
    if [ -e "$APP_DIR" ]; then
        had_existing=1
    fi
    printf '%s' "$had_existing" > "$TXN_DIR/had_app"

    had_bin=0
    if [ -f "$TARGET" ] && [ ! -L "$TARGET" ]; then
        cp -p "$TARGET" "$BIN_BACKUP" || die "cannot back up existing CLI binary"
        had_bin=1
    fi
    printf '%s' "$had_bin" > "$TXN_DIR/had_bin"
    TXN_ACTIVE=1

    if [ "$had_existing" -eq 1 ]; then
        move_replace "$APP_DIR" "$APP_BACKUP" || die "cannot move existing desktop app aside"
    fi
    if ! move_replace "$APP_STAGING" "$APP_DIR"; then
        restore_txn_dir "$TXN_DIR" || true
        TXN_ACTIVE=0
        die "cannot publish desktop app to $APP_DIR"
    fi
    APP_STAGING=""
    if ! move_replace "$BIN_STAGING" "$TARGET"; then
        restore_txn_dir "$TXN_DIR" || true
        TXN_ACTIVE=0
        die "cannot publish CLI binary to $TARGET"
    fi
    BIN_STAGING=""
    : > "$TXN_DIR/committed"
    TXN_ACTIVE=0
    [ "$had_existing" -eq 1 ] && rm -rf "$APP_BACKUP" || true
    [ "$had_bin" -eq 1 ] && rm -f "$BIN_BACKUP" || true
    rm -rf "$TXN_DIR"
    TXN_DIR=""
    APP_BACKUP=""
    BIN_BACKUP=""
    echo "Installed $TARGET"
    echo "Installed desktop app in $APP_DIR"

    if [ -f "$APP_DIR/gale.desktop.in" ] && mkdir -p "$MENU_DIR" 2>/dev/null; then
        # Paths are filled in here, not baked into the archive: the tarball is
        # extracted wherever the user put it.
        sed -e "s|@EXEC@|$APP_DIR/gale-desktop|" \
            -e "s|@ICON@|$APP_DIR/assets/gale.png|" \
            "$APP_DIR/gale.desktop.in" > "$MENU_ENTRY"
        chmod 0644 "$MENU_ENTRY"
        command -v update-desktop-database >/dev/null 2>&1 && \
            update-desktop-database "$MENU_DIR" 2>/dev/null || true
        echo "Installed the menu entry $MENU_ENTRY"
    else
        echo "warning: no menu entry was written; start $APP_DIR/gale-desktop yourself" >&2
    fi
else
    BIN_STAGING="${TARGET}.new.$$"
    install -m 0755 "$SOURCE_BINARY" "$BIN_STAGING" || die "cannot stage CLI binary"
    "$BIN_STAGING" --version >/dev/null 2>&1 || die "staged CLI binary failed smoke check"
    move_replace "$BIN_STAGING" "$TARGET" || die "cannot publish CLI binary to $TARGET"
    BIN_STAGING=""
    echo "Installed $TARGET"
fi

if [ "$INSTALL_SERVICE" -eq 0 ]; then
    if [ "$INSTALL_DESKTOP" -eq 1 ] && [ "$OS" = "Linux" ]; then
        note "open gale from your application menu, or run: $APP_DIR/gale-desktop"
    fi
    note "start the headless gateway with: $TARGET serve"
    exit 0
fi

need_root "--service"
[ "$OS" = "Linux" ] || die "--service is only supported on Linux with systemd"
command -v systemctl >/dev/null 2>&1 || die "systemctl is not available"
if [ "$ASSUME_YES" -eq 0 ] && [ -t 0 ]; then
    printf 'Install and enable the gale systemd service? [y/N] '
    read -r answer
    case "$answer" in
        y|Y|yes|YES) ;;
        *) exit 0 ;;
    esac
fi

UNIT_SOURCE=""
SCRIPT_SOURCE="${BASH_SOURCE[0]:-}"
if [ -n "$SCRIPT_SOURCE" ] && [ -f "$SCRIPT_SOURCE" ]; then
    UNIT_SOURCE="$(cd "$(dirname "$SCRIPT_SOURCE")/.." && pwd)/deploy/gale.service"
fi
if [ ! -f "$UNIT_SOURCE" ]; then
    UNIT_SOURCE="$TMP_DIR/gale.service"
    UNIT_URL="https://raw.githubusercontent.com/${REPO}/${VERSION_REF}/deploy/gale.service"
    curl -fsSL --retry 3 --connect-timeout 15 -o "$UNIT_SOURCE" "$UNIT_URL" || \
        die "cannot download deploy/gale.service from $UNIT_URL"
fi
if ! id gale >/dev/null 2>&1; then
    useradd --system --no-create-home --home-dir "$STATE_DIR" --shell /usr/sbin/nologin gale
fi
install -d -o gale -g gale -m 0750 "$STATE_DIR"
# 0770, not 0750: the service saves the config by writing a temp file next to it
# and renaming it, so it needs write access to the directory to allow the Web
# console to save configuration. root stays the owner; only the group can write.
install -d -o root -g gale -m 0770 "$CONFIG_DIR"
if [ ! -f "$CONFIG_DIR/config.json" ]; then
    GALE_CONFIG="$CONFIG_DIR/config.json" "$TARGET" config init --force >/dev/null
    chown gale:gale "$CONFIG_DIR/config.json"
    chmod 0640 "$CONFIG_DIR/config.json"
fi
install -m 0644 "$UNIT_SOURCE" "$UNIT_PATH"
systemctl daemon-reload
systemctl enable --now gale
