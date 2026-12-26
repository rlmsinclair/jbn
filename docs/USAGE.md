# How to Use JBN (Jailbreak Network)

JBN replaces PSN matchmaking for jailbroken PS5 consoles using a fully decentralized peer-to-peer network. Games think they're talking to PSN — JBN intercepts the API calls and routes everything through Kademlia DHT and ENet instead.

No central servers. No accounts. No Sony communication.

## Prerequisites

### PS5
- Jailbroken PS5 (Relapse FW 7.00-13.60 or ElNino FW 14.40-14.42)
- Payload Manager NG installed
- elfldr running (persists payloads across game launches)
- DNS blocking Sony servers (nanodns or equivalent)
- Network connection (Wi-Fi or Ethernet)

### PC (optional, for crossplay)
- Windows 10/11
- CMake 3.20+, C compiler (MSVC or MinGW)
- Dependencies: jansson, enet, mbedtls (via vcpkg)
- Steam copy of the game

## Step 1: Build for PS5

```bash
# Set up ps5-payload-sdk
export PS5_PAYLOAD_SDK=/path/to/sdk
source $PS5_PAYLOAD_SDK/toolchain/prospero.sh

# Build
cd jbn
mkdir build-ps5 && cd build-ps5
prospero-cmake .. -DPS5_BUILD=ON -DJBN_HAS_SDL=ON
make -j$(nproc)
```

**Outputs:**
- `daemon/jbn-daemon.elf` — background service
- `hook/jbn-hook.sprx` — game injection payload
- `app/jbn-app.elf` — companion homebrew app
- `modules/bloodborne/jbn-mod-CUSA03171.sprx` — Bloodborne module
- `modules/nightreign/jbn-mod-PPSA25380.sprx` — Nightreign module
- `modules/it-takes-two/jbn-mod-PPSA02342.sprx` — It Takes Two module

## Step 2: Install on PS5

Transfer files via FTP (port 2121 on jailbroken PS5):

```
/data/jbn/jbn-daemon.elf
/data/jbn/jbn-hook.sprx
/data/jbn/modules/CUSA03171.sprx    (Bloodborne)
/data/jbn/modules/PPSA25380.sprx    (Nightreign)
/data/jbn/modules/PPSA02342.sprx    (It Takes Two)
```

Install the companion app via ShadowMount+ or Payload Manager — it appears on the PS5 home screen.

Start the daemon via Payload Manager (load `jbn-daemon.elf`) or through the companion app. The daemon persists via elfldr across game launches.

## Step 3: Configure (Optional)

Edit `/data/jbn/jbn.conf` via FTP or the companion app settings screen:

```ini
[network]
dht_port = 6881
enet_port = 6882
nat_port = 6883

[relay]
relay_enabled = false     # Set true to help others relay

[bootstrap]
# Add known JBN nodes for faster discovery
# nodes = 1.2.3.4:6881,5.6.7.8:6881

[logging]
level = info
```

Default config works out of the box — no changes needed for first use.

## Step 4: Play a Game

1. Launch the game normally on PS5
2. JBN auto-detects the game (reads title ID from param.sfo)
3. Loads the matching module (e.g., Bloodborne -> CUSA03171.sprx)
4. Hooks NpMatching2 — the game thinks it's talking to PSN
5. Matchmaking works as normal — the game's UI handles everything

### Bloodborne

- Ring the **Beckoning Bell** -> JBN creates a room on DHT
- Another player rings **Small Resonant Bell** -> JBN searches DHT, finds your room
- Level range, password, and area matching all work per FromSoftware rules
- Connection established via ENet (NAT traversal is automatic)

### Elden Ring Nightreign

- Start matchmaking (random, password, or friend invite)
- JBN creates/searches rooms on DHT with matching attributes
- Password matching, difficulty, run type, region, and level range all enforced
- 3-player sessions just like official matchmaking

### It Takes Two

- Start online co-op -> JBN creates a private room with invite code
- Share the invite code with your friend
- Friend enters code -> JBN finds and joins your room
- 2-player session established (Friend's Pass supported)

## Step 5: Monitor with Companion App

Open **JBN App** from the PS5 home screen:

| Screen | What it shows |
|--------|--------------|
| **Home** | Network status, NAT type, active session |
| **Game Browser** | Games with player counts, room lists, join rooms |
| **Diagnostics** | NAT test, DHT health, connection test, logs |
| **Settings** | Ports, bootstrap nodes, relay, identity |
| **Modules** | Installed modules, check for updates, install new ones |

**Controls:** D-pad navigate, X select, O back, Triangle refresh, L1/R1 switch screens

## Step 6: PC Crossplay (Optional)

### Build for PC

```bash
cd jbn
mkdir build-pc && cd build-pc
cmake .. -DJBN_BUILD_PC=ON
make -j$(nproc)
```

### Install Steam Hook

1. Navigate to the game's Steam directory (e.g., `steamapps/common/ELDEN RING NIGHTREIGN/`)
2. Rename `steam_api64.dll` to `steam_api64_v.dll`
3. Copy JBN's `steam_api64.dll` (the proxy) into the game directory
4. Copy the game's PC module DLL to the JBN modules directory

### Run

1. Start `jbn-daemon` (or use `jbn-pc --daemon`)
2. Launch the game through Steam — JBN hooks automatically
3. PS5 and PC players find each other on the same DHT (same title ID keys)

### PC Companion App

```bash
./jbn-pc          # Terminal UI
./jbn-pc --daemon # Also starts daemon in background
```

Commands: `status`, `games`, `rooms <game>`, `create <game>`, `join <room>`, `leave`, `diag`, `config`, `modules list`, `help`

## Testing Without a PS5

```bash
# Start mock daemon (returns realistic fake data)
python3 tools/mock_daemon.py

# Test IPC commands
python3 tools/test_ipc.py

# Test DHT connectivity
python3 tools/test_dht.py
```

## How It Works

```
Game calls PSN API (e.g., CreateJoinRoom)
  -> jbn-hook intercepts via inline detour
  -> Translates to JSON IPC message
  -> Sends to jbn-daemon via Unix socket
  -> Daemon announces room to DHT (Kademlia)
  -> Other JBN nodes discover via DHT search
  -> NAT traversal (STUN reflection + hole punch)
  -> ENet P2P connection established
  -> Game data flows peer-to-peer
  -> Game thinks it's connected via PSN
```

## Verification

| Test | How to verify |
|------|--------------|
| Daemon running | Companion app Home shows "Connected", DHT node count > 0 |
| NAT traversal | Diagnostics screen shows NAT type (Full Cone = best) |
| Game hooking | Launch game, check daemon logs for "hook initialized" |
| Matchmaking | Two PS5s: one creates room, other searches and finds it |
| Crossplay | PS5 creates room, PC searches same game, finds and joins |
| Voice chat | In-game, hold PTT button, other player hears audio |

## Supported Games

| Game | Title ID | Players | Features |
|------|----------|---------|----------|
| Bloodborne | CUSA03171 | 1-3 | Co-op (bells), invasions, password, level/area matching |
| Elden Ring Nightreign | PPSA25380 | 1-3 | Random/password matching, difficulty, run types, crossplay |
| It Takes Two | PPSA02342 | 2 | Invite code co-op, Friend's Pass, crossplay |

Adding support for new games: copy `modules/template/`, fill in the dispatch table with game-specific matchmaking attributes, build, and deploy.
