#!/usr/bin/env bash
set -euo pipefail

# JBN Installer — macOS / Linux
# Downloads the latest release and sets up everything automatically.

REPO="rlmsinclair/jbn"
INSTALL_DIR="${JBN_HOME:-$HOME/.jbn}"
DAEMON_BIN="$INSTALL_DIR/bin/jbn-daemon"
PC_BIN="$INSTALL_DIR/bin/jbn-pc"
HOOK_LIB=""
MODULE_DIR="$INSTALL_DIR/modules"

# --- Helpers ---

info()  { printf '\033[1;34m==>\033[0m \033[1m%s\033[0m\n' "$*"; }
ok()    { printf '\033[1;32m==>\033[0m %s\n' "$*"; }
warn()  { printf '\033[1;33m==>\033[0m %s\n' "$*"; }
err()   { printf '\033[1;31m==>\033[0m %s\n' "$*" >&2; }
die()   { err "$@"; exit 1; }

command_exists() { command -v "$1" >/dev/null 2>&1; }

# --- Detect platform ---

detect_platform() {
    local os arch
    os="$(uname -s)"
    arch="$(uname -m)"

    case "$os" in
        Darwin)
            case "$arch" in
                arm64)  PLATFORM="macos-arm64" ;;
                x86_64) PLATFORM="macos-x86_64" ;;
                *)      die "Unsupported macOS architecture: $arch" ;;
            esac
            HOOK_LIB="steam_api64.so"
            ;;
        Linux)
            case "$arch" in
                x86_64)  PLATFORM="linux-x86_64" ;;
                aarch64) PLATFORM="linux-arm64" ;;
                *)       die "Unsupported Linux architecture: $arch" ;;
            esac
            HOOK_LIB="steam_api64.so"
            ;;
        *)
            die "Unsupported OS: $os (use install.ps1 for Windows)"
            ;;
    esac

    info "Detected platform: $PLATFORM"
}

# --- Download latest release ---

download_release() {
    info "Fetching latest release from GitHub..."

    local asset_url
    if command_exists gh; then
        asset_url=$(gh release view --repo "$REPO" --json assets \
            --jq ".assets[] | select(.name | contains(\"$PLATFORM\")) | .url" 2>/dev/null || true)
    fi

    if [ -z "${asset_url:-}" ]; then
        # Fallback: use GitHub API directly
        asset_url=$(curl -sL "https://api.github.com/repos/$REPO/releases/latest" \
            | grep -o "\"browser_download_url\": *\"[^\"]*${PLATFORM}[^\"]*\"" \
            | head -1 \
            | cut -d'"' -f4)
    fi

    if [ -z "${asset_url:-}" ]; then
        die "No release found for platform: $PLATFORM
  Available releases: https://github.com/$REPO/releases"
    fi

    local tmpfile
    tmpfile="$(mktemp)"
    info "Downloading $asset_url..."
    curl -sL "$asset_url" -o "$tmpfile"

    info "Extracting to $INSTALL_DIR..."
    mkdir -p "$INSTALL_DIR/bin" "$MODULE_DIR"
    tar xzf "$tmpfile" -C "$INSTALL_DIR" --strip-components=1
    rm -f "$tmpfile"

    # Move binaries into bin/ and normalize names
    for f in jbn-daemon jbn-daemon.elf jbn-pc; do
        [ -f "$INSTALL_DIR/$f" ] && mv "$INSTALL_DIR/$f" "$INSTALL_DIR/bin/"
    done
    # Rename .elf to plain name on PC platforms
    [ -f "$INSTALL_DIR/bin/jbn-daemon.elf" ] && [ ! -f "$INSTALL_DIR/bin/jbn-daemon" ] && \
        mv "$INSTALL_DIR/bin/jbn-daemon.elf" "$INSTALL_DIR/bin/jbn-daemon"
    # Move hook lib
    [ -f "$INSTALL_DIR/$HOOK_LIB" ] && mv "$INSTALL_DIR/$HOOK_LIB" "$INSTALL_DIR/bin/"
    # Move modules
    for f in "$INSTALL_DIR"/modules/*.dylib "$INSTALL_DIR"/modules/*.so "$INSTALL_DIR"/modules/*.dll; do
        [ -f "$f" ] && mv "$f" "$MODULE_DIR/" 2>/dev/null || true
    done

    chmod +x "$INSTALL_DIR/bin/"* 2>/dev/null || true
    ok "Installed to $INSTALL_DIR"
}

# --- Find Steam games ---

find_steam_dirs() {
    local dirs=()

    # Common Steam library paths
    local candidates=(
        "$HOME/.steam/steam/steamapps/common"
        "$HOME/.local/share/Steam/steamapps/common"
        "$HOME/Library/Application Support/Steam/steamapps/common"
    )

    # Also parse libraryfolders.vdf for extra library paths
    local vdf_paths=(
        "$HOME/.steam/steam/steamapps/libraryfolders.vdf"
        "$HOME/.local/share/Steam/steamapps/libraryfolders.vdf"
        "$HOME/Library/Application Support/Steam/steamapps/libraryfolders.vdf"
    )
    for vdf in "${vdf_paths[@]}"; do
        if [ -f "$vdf" ]; then
            while IFS= read -r line; do
                local p
                p=$(echo "$line" | grep -o '"path".*"[^"]*"' | tail -1 | rev | cut -d'"' -f2 | rev)
                [ -n "$p" ] && [ -d "$p/steamapps/common" ] && candidates+=("$p/steamapps/common")
            done < "$vdf"
        fi
    done

    for d in "${candidates[@]}"; do
        [ -d "$d" ] && dirs+=("$d")
    done

    # Deduplicate
    printf '%s\n' "${dirs[@]}" | sort -u
}

# Game directory names and their module files (parallel arrays for bash 3.2)
GAME_NAMES=("ELDEN RING NIGHTREIGN" "It Takes Two")
GAME_MODULES=("jbn-mod-nightreign" "jbn-mod-it-takes-two")

install_steam_hooks() {
    info "Searching for supported Steam games..."

    local found=0
    while IFS= read -r steam_common; do
        [ -z "$steam_common" ] && continue

        local i=0
        while [ "$i" -lt "${#GAME_NAMES[@]}" ]; do
            local game_dir="${GAME_NAMES[$i]}"
            local module_name="${GAME_MODULES[$i]}"
            i=$((i + 1))

            local game_path="$steam_common/$game_dir"
            [ -d "$game_path" ] || continue

            info "Found: $game_dir"

            # Check for existing steam_api64
            local api_path="$game_path/steam_api64"
            local orig_ext="" hook_ext=""

            if [ -f "${api_path}.dll" ]; then
                orig_ext=".dll"; hook_ext=".dll"
            elif [ -f "${api_path}.so" ]; then
                orig_ext=".so"; hook_ext=".so"
            elif [ -f "${api_path}.dylib" ]; then
                orig_ext=".dylib"; hook_ext=".dylib"
            fi

            if [ -n "$orig_ext" ]; then
                local orig="${api_path}${orig_ext}"
                local backup="${api_path}_v${orig_ext}"

                if [ ! -f "$backup" ]; then
                    info "  Backing up original steam_api64${orig_ext} -> steam_api64_v${orig_ext}"
                    cp "$orig" "$backup"
                else
                    info "  Backup already exists: steam_api64_v${orig_ext}"
                fi

                local hook_src="$INSTALL_DIR/bin/$HOOK_LIB"
                if [ -f "$hook_src" ]; then
                    cp "$hook_src" "$orig"
                    ok "  Installed hook proxy"
                else
                    warn "  Hook library not found: $hook_src"
                fi
            fi

            # Copy game module
            for ext in .dylib .so .dll; do
                local mod_src="$MODULE_DIR/${module_name}${ext}"
                if [ -f "$mod_src" ]; then
                    mkdir -p "$game_path/jbn-modules"
                    cp "$mod_src" "$game_path/jbn-modules/"
                    ok "  Installed module: ${module_name}${ext}"
                    break
                fi
            done

            found=$((found + 1))
        done
    done <<< "$(find_steam_dirs)"

    if [ "$found" -eq 0 ]; then
        warn "No supported Steam games found. You can install hooks manually later."
    else
        ok "Installed hooks for $found game(s)"
    fi
}

# --- Add to PATH ---

setup_path() {
    local shell_rc=""
    local bin_dir="$INSTALL_DIR/bin"

    case "${SHELL:-}" in
        */zsh)  shell_rc="$HOME/.zshrc" ;;
        */bash) shell_rc="$HOME/.bashrc" ;;
        */fish) shell_rc="$HOME/.config/fish/config.fish" ;;
    esac

    if [ -n "$shell_rc" ] && [ -f "$shell_rc" ]; then
        if ! grep -q "jbn" "$shell_rc" 2>/dev/null; then
            if [[ "$shell_rc" == *fish* ]]; then
                echo "set -gx PATH \"$bin_dir\" \$PATH" >> "$shell_rc"
            else
                echo "export PATH=\"$bin_dir:\$PATH\"" >> "$shell_rc"
            fi
            ok "Added $bin_dir to PATH in $(basename "$shell_rc")"
        fi
    fi
}

# --- Create launchd / systemd service ---

setup_service() {
    local daemon="$INSTALL_DIR/bin/jbn-daemon"
    [ -f "$daemon" ] || daemon="$INSTALL_DIR/bin/jbn-daemon.elf"
    [ -f "$daemon" ] || return 0

    if [ "$(uname -s)" = "Darwin" ]; then
        local plist="$HOME/Library/LaunchAgents/com.jbn.daemon.plist"
        if [ ! -f "$plist" ]; then
            mkdir -p "$(dirname "$plist")"
            cat > "$plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key>
    <string>com.jbn.daemon</string>
    <key>ProgramArguments</key>
    <array>
        <string>$daemon</string>
    </array>
    <key>RunAtLoad</key>
    <false/>
    <key>KeepAlive</key>
    <false/>
    <key>StandardOutPath</key>
    <string>$INSTALL_DIR/jbn-daemon.log</string>
    <key>StandardErrorPath</key>
    <string>$INSTALL_DIR/jbn-daemon.log</string>
</dict>
</plist>
PLIST
            ok "Created launchd service (start with: launchctl load $plist)"
        fi
    elif command_exists systemctl; then
        local unit="$HOME/.config/systemd/user/jbn-daemon.service"
        if [ ! -f "$unit" ]; then
            mkdir -p "$(dirname "$unit")"
            cat > "$unit" <<UNIT
[Unit]
Description=JBN Daemon
After=network.target

[Service]
Type=simple
ExecStart=$daemon
Restart=on-failure
RestartSec=5

[Install]
WantedBy=default.target
UNIT
            systemctl --user daemon-reload 2>/dev/null || true
            ok "Created systemd service (start with: systemctl --user start jbn-daemon)"
        fi
    fi
}

# --- PS5 install via FTP ---

uninstall_ps5() {
    local ps5_ip="${1:-}"
    if [ -z "$ps5_ip" ]; then
        die "Usage: $0 --ps5-uninstall <PS5_IP_ADDRESS>
  Removes JBN from a jailbroken PS5 via FTP (port 2121)."
    fi

    info "Uninstalling JBN from PS5 at $ps5_ip..."

    # List and delete all files in /data/jbn/
    local filelist
    filelist="$(curl -s --list-only "ftp://$ps5_ip:2121/data/jbn/" 2>/dev/null || true)"

    if [ -z "$filelist" ]; then
        warn "Nothing found at /data/jbn/ — already uninstalled?"
        return 0
    fi

    # Delete module files first
    local modlist
    modlist="$(curl -s --list-only "ftp://$ps5_ip:2121/data/jbn/modules/" 2>/dev/null || true)"
    if [ -n "$modlist" ]; then
        while IFS= read -r f; do
            [ -z "$f" ] && continue
            info "  Removing modules/$f..."
            curl -s "ftp://$ps5_ip:2121" -Q "DELE /data/jbn/modules/$f" 2>/dev/null || true
        done <<< "$modlist"
        curl -s "ftp://$ps5_ip:2121" -Q "RMD /data/jbn/modules" 2>/dev/null || true
    fi

    # Delete top-level files
    while IFS= read -r f; do
        [ -z "$f" ] && continue
        [ "$f" = "modules" ] && continue
        info "  Removing $f..."
        curl -s "ftp://$ps5_ip:2121" -Q "DELE /data/jbn/$f" 2>/dev/null || true
    done <<< "$filelist"

    # Remove directory
    curl -s "ftp://$ps5_ip:2121" -Q "RMD /data/jbn" 2>/dev/null || true

    ok "JBN removed from PS5."
}

install_ps5() {
    local ps5_ip="${1:-}"
    if [ -z "$ps5_ip" ]; then
        die "Usage: $0 --ps5 <PS5_IP_ADDRESS>
  Installs JBN to a jailbroken PS5 via FTP (port 2121).
  The PS5 must be jailbroken and have FTP access enabled."
    fi

    info "Installing to PS5 at $ps5_ip..."

    # Download PS5 release
    local asset_url
    asset_url=$(curl -sL "https://api.github.com/repos/$REPO/releases/latest" \
        | grep -o '"browser_download_url": *"[^"]*ps5[^"]*"' \
        | head -1 \
        | cut -d'"' -f4)

    [ -z "$asset_url" ] && die "No PS5 release found"

    local tmpdir
    tmpdir="$(mktemp -d)"
    info "Downloading PS5 release..."
    curl -sL "$asset_url" | tar xz -C "$tmpdir" --strip-components=1

    # FTP upload
    if ! command_exists curl; then
        die "curl is required for FTP upload"
    fi

    info "Uploading to PS5 via FTP..."

    # Create directories
    curl -s --ftp-create-dirs "ftp://$ps5_ip:2121/data/jbn/" -Q "MKD /data/jbn/modules" 2>/dev/null || true

    # Upload files
    for f in "$tmpdir"/*.elf "$tmpdir"/*.sprx; do
        [ -f "$f" ] || continue
        local name
        name="$(basename "$f")"
        info "  Uploading $name..."
        curl -s -T "$f" "ftp://$ps5_ip:2121/data/jbn/$name"
    done

    for f in "$tmpdir"/modules/*.sprx; do
        [ -f "$f" ] || continue
        local name
        name="$(basename "$f")"
        info "  Uploading modules/$name..."
        curl -s -T "$f" "ftp://$ps5_ip:2121/data/jbn/modules/$name"
    done

    rm -rf "$tmpdir"
    ok "PS5 installation complete!
  Load jbn-daemon.elf via Payload Manager to start."
}

# --- Uninstall ---

uninstall() {
    info "Uninstalling JBN..."

    # Remove Steam hooks
    while IFS= read -r steam_common; do
        [ -z "$steam_common" ] && continue
        local i=0
        while [ "$i" -lt "${#GAME_NAMES[@]}" ]; do
            local game_dir="${GAME_NAMES[$i]}"
            i=$((i + 1))
            local game_path="$steam_common/$game_dir"
            [ -d "$game_path" ] || continue

            # Restore original steam_api64
            for ext in .dll .so .dylib; do
                local backup="${game_path}/steam_api64_v${ext}"
                local orig="${game_path}/steam_api64${ext}"
                if [ -f "$backup" ]; then
                    mv "$backup" "$orig"
                    ok "Restored original steam_api64${ext} in $game_dir"
                fi
            done

            rm -rf "$game_path/jbn-modules"
        done
    done <<< "$(find_steam_dirs)"

    # Remove services
    local plist="$HOME/Library/LaunchAgents/com.jbn.daemon.plist"
    [ -f "$plist" ] && launchctl unload "$plist" 2>/dev/null && rm "$plist"

    local unit="$HOME/.config/systemd/user/jbn-daemon.service"
    if [ -f "$unit" ]; then
        systemctl --user stop jbn-daemon 2>/dev/null || true
        systemctl --user disable jbn-daemon 2>/dev/null || true
        rm "$unit"
        systemctl --user daemon-reload 2>/dev/null || true
    fi

    # Remove install directory
    rm -rf "$INSTALL_DIR"
    ok "JBN uninstalled. Steam game hooks restored."
}

# --- Main ---

main() {
    echo ""
    echo "  ╔═══════════════════════════════╗"
    echo "  ║     JBN — Jailbreak Network   ║"
    echo "  ╚═══════════════════════════════╝"
    echo ""

    case "${1:-}" in
        --ps5)
            install_ps5 "${2:-}"
            ;;
        --ps5-uninstall)
            uninstall_ps5 "${2:-}"
            ;;
        --uninstall)
            uninstall
            ;;
        --help|-h)
            echo "Usage: $0 [options]"
            echo ""
            echo "  (no args)              Install JBN for PC (auto-detect platform)"
            echo "  --ps5 <IP>             Install JBN to PS5 via FTP"
            echo "  --ps5-uninstall <IP>   Remove JBN from PS5 via FTP"
            echo "  --uninstall            Remove JBN and restore Steam hooks"
            echo "  --help                 Show this help"
            echo ""
            echo "Environment:"
            echo "  JBN_HOME          Override install directory (default: ~/.jbn)"
            ;;
        *)
            detect_platform
            download_release
            install_steam_hooks
            setup_path
            setup_service

            echo ""
            ok "JBN installed successfully!"
            echo ""
            echo "  Start the daemon:  jbn-daemon"
            echo "  Companion app:     jbn-pc"
            echo "  Uninstall:         $0 --uninstall"
            echo ""
            echo "  Launch a supported game through Steam — JBN hooks automatically."
            echo ""
            ;;
    esac
}

main "$@"
