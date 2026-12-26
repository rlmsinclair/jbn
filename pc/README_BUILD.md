# JBN PC Build

PC crossplay components: Steam API hook, terminal companion app, and game modules.

## Dependencies

- CMake >= 3.20
- C11 compiler (gcc, clang, or MSVC)
- jansson (JSON)
- enet (reliable UDP)
- mbedtls (crypto / Ed25519)
- jech/dht (Kademlia DHT)

### macOS

```
brew install jansson enet mbedtls
```

jech/dht must be built from source:

```
git clone https://github.com/jech/dht.git
cd dht && make && sudo make install
```

### Linux (Debian/Ubuntu)

```
apt install libjansson-dev libenet-dev libmbedtls-dev
```

jech/dht: build from source as above.

### Windows

```
vcpkg install jansson enet mbedtls
```

Pass `-DCMAKE_TOOLCHAIN_FILE=[vcpkg root]/scripts/buildsystems/vcpkg.cmake` to CMake.
jech/dht: build from source or add to your vcpkg overlay.

## Build

From the repository root:

```
mkdir build && cd build
cmake ..
cmake --build .
```

This builds everything: core, daemon, PC hook, PC app, and PC modules.

To build only the PC subtree against an existing core library:

```
mkdir build-pc && cd build-pc
cmake ../pc -Djbn-core_DIR=<path-to-core-build>
cmake --build .
```

## Usage

### Windows (DLL proxy)

1. Copy the built `steam_api64.dll` into the target game directory
   (rename the original to `steam_api64_original.dll`).
2. Start `jbn-daemon` in the background.
3. Launch the game. The proxy DLL intercepts Steam matchmaking calls and
   routes them through JBN.

### macOS / Linux (LD_PRELOAD)

```
# Start the daemon
./jbn-daemon &

# Launch the game with the hook
LD_PRELOAD=./libjbn-steam-hook.so ./game_binary        # Linux
DYLD_INSERT_LIBRARIES=./libjbn-steam-hook.dylib ./game  # macOS
```

### Companion App

Run `jbn-app-pc` to monitor network status, browse rooms, and configure settings
from the terminal.
