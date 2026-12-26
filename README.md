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

jbn-app.elf         PS5 companion app: network status, game browser,
                    diagnostics, settings, module management

jbn-pc              PC companion app (terminal UI)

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
- **Voice chat** — Push-to-talk with PCM16/Opus codec support
- **LAN discovery** — mDNS for instant local peer finding
- **Module distribution** — DHT-based module updates with Ed25519 signature verification
- **Optional DTLS** — Encrypted peer-to-peer traffic via mbedtls

## Building

### Prerequisites

- CMake 3.20+
- C11 compiler
- jansson, enet, mbedtls 3.x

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

Outputs: `jbn-daemon.elf`, `jbn-pc`, `steam_api64.so`/`.dll`, game module `.dylib`/`.dll` files.

## Installation

### PS5

1. FTP the built files to `/data/jbn/` on the PS5
2. Load `jbn-daemon.elf` via Payload Manager
3. Launch a game — the hook auto-detects the title and loads the right module

### PC crossplay

1. In the game's Steam directory, rename `steam_api64.dll` to `steam_api64_v.dll`
2. Drop JBN's `steam_api64.dll` proxy in its place
3. Start `jbn-daemon`, then launch the game through Steam

See [docs/USAGE.md](docs/USAGE.md) for detailed instructions.

## Downloads

Pre-built binaries are available on the [Releases](../../releases) page.

## Project structure

```
core/           Portable library: DHT, transport, NAT, relay, identity, IPC
daemon/         Background service (event loop, session management)
hook/           PS5 payload (NpMatching2 + CppWebApi hooks, SFO parser)
app/            PS5 companion homebrew app (SDL2 UI)
pc/hook/        Steam DLL proxy hook
pc/app/         PC terminal companion app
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
