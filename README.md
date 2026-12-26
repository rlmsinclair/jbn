# JBN — Jailbreak Network

Fully decentralized multiplayer for jailbroken PS5 consoles. No central servers, no accounts, no Sony communication.

JBN hooks the PS5's matchmaking APIs (NpMatching2, CppWebApi) so games think they're talking to PSN. Under the hood, everything routes through Kademlia DHT for peer discovery and ENet for P2P transport — the same approach BitTorrent uses, applied to game matchmaking.

## How it works

```
Game calls PSN matchmaking API
  → jbn-hook intercepts via inline detour
  → Translates to IPC message → jbn-daemon
  → Daemon announces/searches DHT (Kademlia)
  → NAT traversal (STUN reflection + hole punch)
  → ENet P2P connection established
  → Game thinks it's connected via PSN
```

## Supported games

| Game | Players | PS5 | Windows | macOS | Linux |
|------|---------|-----|---------|-------|-------|
| Bloodborne | 1-3 | Yes | No | No | No |
| Elden Ring Nightreign | 1-3 | Yes | Yes | Yes | Yes |
| It Takes Two | 2 | Yes | Yes | Yes | Yes |

Each game has a dedicated module that translates its specific matchmaking attributes (level ranges, passwords, region filters, etc.) into DHT queries. Adding a new game means writing one module — the core infrastructure is game-agnostic.

## Architecture

```
jbn-daemon          Background service: DHT node, matchmaking engine,
                    NAT traversal, relay fallback, mDNS LAN discovery

jbn-hook.sprx       PS5 payload: hooks NpMatching2/CppWebApi, translates
                    game API calls to IPC commands for the daemon

jbn-app.elf         SDL2 companion app: network status, game browser,
                    diagnostics, settings, module management (PS5 + PC)

gui/                Shared SDL2/SDL2_ttf GUI library used by the companion app

steam_api64.dll     Steam DLL proxy for PC crossplay — intercepts
                    ISteamMatchmaking and routes through JBN

modules/            Per-game matchmaking logic (PS5 .sprx + PC .dll)
```

## Features

- **Kademlia DHT** — Peer discovery via Mainline DHT (BEP-5), same network as BitTorrent
- **ENet P2P** — Reliable UDP transport with 4 channels (control, reliable, unreliable, voice)
- **NAT traversal** — STUN-style reflection via DHT peers, simultaneous-open hole punching, relay fallback
- **Auto host selection** — Best-connection host picked automatically, with failover on disconnect
- **Ed25519 identity** — Cryptographic node identity, no accounts needed
- **PC crossplay** — Steam hook proxy puts PC and PS5 players on the same DHT
- **Cross-platform SDL2 companion app** — Unified GUI for PS5 and PC (macOS/Linux/Windows)
- **Voice chat** — Push-to-talk with PCM16/Opus codec support
- **LAN discovery** — mDNS for instant local peer finding
- **Module distribution** — DHT-based module updates with Ed25519 signature verification
- **Optional DTLS** — Encrypted peer-to-peer traffic via mbedtls

## Building

### Prerequisites

- CMake 3.20+
- C11 compiler
- jansson, enet, mbedtls 3.x
- SDL2, SDL2_ttf (PC builds: `brew install sdl2 sdl2_ttf` on macOS, `apt install libsdl2-dev libsdl2-ttf-dev` on Linux)

### PS5

```bash
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
export LLVM_CONFIG=$(brew --prefix llvm)/bin/llvm-config

mkdir build-ps5 && cd build-ps5
cmake .. \
  -DCMAKE_TOOLCHAIN_FILE=$PS5_PAYLOAD_SDK/toolchain/prospero.cmake \
  -DPS5_BUILD=ON \
  -DPS5_PAYLOAD_SDK=$PS5_PAYLOAD_SDK
make -j$(nproc)
```

Outputs: `jbn-daemon.elf`, `jbn-hook.sprx`, `jbn-app.elf`, game module `.sprx` files.

### PC / macOS / Linux

```bash
mkdir build-pc && cd build-pc
cmake .. -DJBN_BUILD_PC=ON
make -j$(nproc)
```

Outputs: `jbn-daemon.elf`, `jbn-app`, `steam_api64.so`/`.dll`, game module `.dylib`/`.dll` files.

## Quick install

### PC (macOS / Linux)

```bash
curl -sL https://raw.githubusercontent.com/rlmsinclair/jbn/main/scripts/install.sh | bash
```

Downloads the latest release, installs to `~/.jbn`, auto-detects supported Steam games, and sets up the hook proxy.

### PC (Windows)

```powershell
irm https://raw.githubusercontent.com/rlmsinclair/jbn/main/scripts/install.ps1 | iex
```

Downloads the latest release, installs to `%APPDATA%\jbn`, finds Steam games, installs the DLL proxy, and adds a Start Menu shortcut.

### PS5

```bash
curl -sL https://raw.githubusercontent.com/rlmsinclair/jbn/main/scripts/install.sh | bash -s -- --ps5 <PS5_IP>
```

Downloads the PS5 release and uploads everything to `/data/jbn/` via FTP. Then load `jbn-daemon.elf` via Payload Manager.

### Uninstall

```bash
# macOS / Linux
~/.jbn/scripts/install.sh --uninstall

# Windows
& "$env:APPDATA\jbn\scripts\install.ps1" -Uninstall
```

Removes JBN and restores original Steam DLLs.

### Manual install

Pre-built binaries are also available on the [Releases](../../releases) page. See [docs/USAGE.md](docs/USAGE.md) for manual setup instructions.

## Project structure

```
core/           Portable library: DHT, transport, NAT, relay, identity, IPC
daemon/         Background service (event loop, session management)
hook/           PS5 payload (NpMatching2 + CppWebApi hooks, SFO parser)
app/            Cross-platform SDL2 companion app (PS5 + PC)
gui/            Shared SDL2/SDL2_ttf GUI library (widgets, theming, layout)
pc/hook/        Steam DLL proxy hook
pc/modules/     PC game modules
modules/        PS5 game modules (Bloodborne, Nightreign, It Takes Two)
third_party/    Vendored dependencies (jech/dht)
tools/          Mock daemon, IPC tester, DHT tester, module signing
docs/           Usage guide
```

## Requirements

- **PS5**: Jailbroken (firmware 7.00–14.42), Payload Manager NG, elfldr, DNS blocking Sony servers
- **PC**: Windows 10/11 or macOS/Linux, Steam copy of the game

## License

This project is provided as-is for educational and research purposes.
