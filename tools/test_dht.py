#!/usr/bin/env python3
"""
DHT connectivity test for JBN.

Joins the BitTorrent Mainline DHT, searches for the JBN bootstrap
info-hash SHA1("jbn:v1:bootstrap"), and reports how many JBN nodes
are found.  Zero is expected when no other JBN nodes are running.

Also reports general DHT health: routing table size, bootstrap success,
and latency to initial peers.

Usage:
    python3 test_dht.py [--port 6991] [--timeout 30]

No external dependencies -- uses only the Python 3 standard library.
"""

import argparse
import hashlib
import os
import random
import socket
import struct
import sys
import time

# ---------------------------------------------------------------------------
# Constants (matching core/include/jbn/config.h and dht_node.h)
# ---------------------------------------------------------------------------
JBN_BOOTSTRAP_KEY = "jbn:v1:bootstrap"
JBN_DHT_PORT = 6881

# Well-known BitTorrent DHT bootstrap nodes
BOOTSTRAP_NODES = [
    ("router.bittorrent.com", 6881),
    ("dht.transmissionbt.com", 6881),
    ("router.utorrent.com", 6881),
    ("dht.libtorrent.org", 25401),
]

# KRPC transaction IDs
_tid_counter = 0

def _next_tid() -> bytes:
    global _tid_counter
    _tid_counter += 1
    return struct.pack(">H", _tid_counter & 0xFFFF)

# ---------------------------------------------------------------------------
# Bencode (minimal, stdlib-only)
# ---------------------------------------------------------------------------

def bencode(obj) -> bytes:
    if isinstance(obj, int):
        return f"i{obj}e".encode()
    if isinstance(obj, bytes):
        return f"{len(obj)}:".encode() + obj
    if isinstance(obj, str):
        b = obj.encode("utf-8")
        return f"{len(b)}:".encode() + b
    if isinstance(obj, list):
        return b"l" + b"".join(bencode(x) for x in obj) + b"e"
    if isinstance(obj, dict):
        items = sorted(obj.items(), key=lambda kv: kv[0] if isinstance(kv[0], bytes) else kv[0].encode())
        return b"d" + b"".join(bencode(k) + bencode(v) for k, v in items) + b"e"
    raise TypeError(f"Cannot bencode {type(obj)}")


def bdecode(data: bytes, idx: int = 0):
    if data[idx:idx+1] == b"i":
        end = data.index(b"e", idx + 1)
        return int(data[idx+1:end]), end + 1
    if data[idx:idx+1] == b"l":
        result = []
        idx += 1
        while data[idx:idx+1] != b"e":
            val, idx = bdecode(data, idx)
            result.append(val)
        return result, idx + 1
    if data[idx:idx+1] == b"d":
        result = {}
        idx += 1
        while data[idx:idx+1] != b"e":
            key, idx = bdecode(data, idx)
            val, idx = bdecode(data, idx)
            result[key] = val
        return result, idx + 1
    if data[idx:idx+1].isdigit():
        colon = data.index(b":", idx)
        length = int(data[idx:colon])
        start = colon + 1
        return data[start:start+length], start + length
    raise ValueError(f"Invalid bencode at offset {idx}: {data[idx:idx+10]!r}")


def bdecode_one(data: bytes):
    val, _ = bdecode(data, 0)
    return val

# ---------------------------------------------------------------------------
# Minimal DHT client
# ---------------------------------------------------------------------------

class DHTClient:
    def __init__(self, port: int):
        self.node_id = os.urandom(20)
        self.port = port
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("0.0.0.0", port))
        self.sock.settimeout(2.0)
        self.routing_table: dict[bytes, tuple[str, int]] = {}  # node_id -> (ip, port)
        self.pending: dict[bytes, float] = {}  # tid -> send_time

    def close(self):
        self.sock.close()

    # --- KRPC messages ---

    def _send(self, addr: tuple[str, int], msg: dict):
        try:
            self.sock.sendto(bencode(msg), addr)
        except OSError:
            pass

    def ping(self, addr: tuple[str, int]) -> bytes:
        tid = _next_tid()
        msg = {
            b"t": tid,
            b"y": b"q",
            b"q": b"ping",
            b"a": {b"id": self.node_id},
        }
        self._send(addr, msg)
        self.pending[tid] = time.monotonic()
        return tid

    def find_node(self, addr: tuple[str, int], target: bytes) -> bytes:
        tid = _next_tid()
        msg = {
            b"t": tid,
            b"y": b"q",
            b"q": b"find_node",
            b"a": {b"id": self.node_id, b"target": target},
        }
        self._send(addr, msg)
        self.pending[tid] = time.monotonic()
        return tid

    def get_peers(self, addr: tuple[str, int], info_hash: bytes) -> bytes:
        tid = _next_tid()
        msg = {
            b"t": tid,
            b"y": b"q",
            b"q": b"get_peers",
            b"a": {b"id": self.node_id, b"info_hash": info_hash},
        }
        self._send(addr, msg)
        self.pending[tid] = time.monotonic()
        return tid

    # --- receive / parse ---

    def recv(self, timeout: float = 2.0) -> tuple[dict | None, tuple[str, int] | None]:
        self.sock.settimeout(timeout)
        try:
            data, addr = self.sock.recvfrom(4096)
            msg = bdecode_one(data)
            return msg, addr
        except (socket.timeout, OSError, ValueError):
            return None, None

    def _parse_compact_nodes(self, data: bytes) -> list[tuple[bytes, str, int]]:
        """Parse compact node info (26 bytes each: 20-byte id + 4-byte IP + 2-byte port)."""
        nodes = []
        for i in range(0, len(data) - 25, 26):
            nid = data[i:i+20]
            ip = socket.inet_ntoa(data[i+20:i+24])
            port = struct.unpack("!H", data[i+24:i+26])[0]
            if port > 0:
                nodes.append((nid, ip, port))
        return nodes

    def _parse_compact_peers(self, data: bytes) -> list[tuple[str, int]]:
        """Parse compact peer info (6 bytes each: 4-byte IP + 2-byte port)."""
        peers = []
        for i in range(0, len(data) - 5, 6):
            ip = socket.inet_ntoa(data[i:i+4])
            port = struct.unpack("!H", data[i+4:i+6])[0]
            if port > 0:
                peers.append((ip, port))
        return peers

    # --- high-level operations ---

    def bootstrap(self) -> int:
        """Ping bootstrap nodes and populate routing table.  Returns nodes found."""
        print("[*] Resolving bootstrap nodes...")
        resolved = []
        for host, port in BOOTSTRAP_NODES:
            try:
                ip = socket.gethostbyname(host)
                resolved.append((ip, port))
                print(f"    {host} -> {ip}:{port}")
            except socket.gaierror:
                print(f"    {host} -> FAILED to resolve")

        if not resolved:
            print("[-] No bootstrap nodes resolved")
            return 0

        print(f"[*] Pinging {len(resolved)} bootstrap nodes...")
        for addr in resolved:
            self.ping(addr)

        # Collect responses
        deadline = time.monotonic() + 5.0
        replies = 0
        while time.monotonic() < deadline:
            remaining = deadline - time.monotonic()
            msg, addr = self.recv(timeout=min(remaining, 1.0))
            if msg is None:
                continue

            if msg.get(b"y") == b"r" and b"r" in msg:
                r = msg[b"r"]
                nid = r.get(b"id", b"")
                if len(nid) == 20 and addr:
                    self.routing_table[nid] = addr
                    replies += 1

                # Also parse any nodes in the response
                nodes_data = r.get(b"nodes", b"")
                if nodes_data:
                    for nid2, ip2, port2 in self._parse_compact_nodes(nodes_data):
                        self.routing_table[nid2] = (ip2, port2)

        print(f"[+] Bootstrap: {replies} replies, {len(self.routing_table)} nodes in table")
        return len(self.routing_table)

    def expand_table(self, rounds: int = 2) -> int:
        """Run find_node on random targets to grow the routing table."""
        for r in range(rounds):
            target = os.urandom(20)
            sample = list(self.routing_table.values())
            random.shuffle(sample)
            for addr in sample[:8]:
                self.find_node(addr, target)

            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline:
                remaining = deadline - time.monotonic()
                msg, addr = self.recv(timeout=min(remaining, 0.5))
                if msg is None:
                    continue
                if msg.get(b"y") == b"r" and b"r" in msg:
                    r_body = msg[b"r"]
                    nodes_data = r_body.get(b"nodes", b"")
                    if nodes_data:
                        for nid, ip, port in self._parse_compact_nodes(nodes_data):
                            self.routing_table[nid] = (ip, port)

        print(f"[+] Table expanded to {len(self.routing_table)} nodes")
        return len(self.routing_table)

    def search_jbn(self, info_hash: bytes, timeout: float = 15.0) -> list[tuple[str, int]]:
        """Search for JBN peers announcing at the given info-hash."""
        print(f"[*] Searching for info-hash: {info_hash.hex()}")
        found_peers: list[tuple[str, int]] = []
        queried: set[tuple[str, int]] = set()
        to_query: list[tuple[str, int]] = []

        # Seed with closest nodes (XOR distance)
        def xor_dist(nid: bytes) -> int:
            return int.from_bytes(bytes(a ^ b for a, b in zip(nid, info_hash)), "big")

        ranked = sorted(self.routing_table.items(), key=lambda kv: xor_dist(kv[0]))
        for nid, addr in ranked[:16]:
            to_query.append(addr)

        deadline = time.monotonic() + timeout
        wave = 0

        while time.monotonic() < deadline and wave < 5:
            wave += 1
            batch = []
            while to_query and len(batch) < 8:
                addr = to_query.pop(0)
                if addr not in queried:
                    queried.add(addr)
                    batch.append(addr)

            if not batch:
                break

            for addr in batch:
                self.get_peers(addr, info_hash)

            # Collect responses for this wave
            wave_deadline = min(time.monotonic() + 4.0, deadline)
            while time.monotonic() < wave_deadline:
                remaining = wave_deadline - time.monotonic()
                msg, addr = self.recv(timeout=min(remaining, 0.5))
                if msg is None:
                    continue

                if msg.get(b"y") == b"r" and b"r" in msg:
                    r = msg[b"r"]

                    # Check for actual peers (values)
                    values = r.get(b"values", [])
                    if isinstance(values, list):
                        for v in values:
                            if isinstance(v, bytes) and len(v) == 6:
                                peers = self._parse_compact_peers(v)
                                found_peers.extend(peers)

                    # Check for closer nodes to continue searching
                    nodes_data = r.get(b"nodes", b"")
                    if nodes_data:
                        for nid, ip, port in self._parse_compact_nodes(nodes_data):
                            self.routing_table[nid] = (ip, port)
                            addr_tuple = (ip, port)
                            if addr_tuple not in queried:
                                to_query.append(addr_tuple)

            print(f"    Wave {wave}: queried {len(queried)} nodes, "
                  f"found {len(found_peers)} peers so far")

        # Deduplicate
        unique = list(set(found_peers))
        return unique


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def main():
    parser = argparse.ArgumentParser(description="JBN DHT connectivity test")
    parser.add_argument("--port", type=int, default=0,
                        help="Local UDP port to bind (default: random)")
    parser.add_argument("--timeout", type=int, default=30,
                        help="Total search timeout in seconds (default: 30)")
    args = parser.parse_args()

    # Use an ephemeral port if none specified
    port = args.port if args.port else random.randint(10000, 60000)

    print(f"[*] JBN DHT Connectivity Test")
    print(f"[*] Local port: {port}")
    print()

    # Compute the JBN bootstrap info-hash
    bootstrap_hash = hashlib.sha1(JBN_BOOTSTRAP_KEY.encode("utf-8")).digest()
    print(f"[*] JBN bootstrap key: \"{JBN_BOOTSTRAP_KEY}\"")
    print(f"[*] Info-hash:         {bootstrap_hash.hex()}")
    print()

    client = DHTClient(port)

    try:
        # Phase 1: Bootstrap into the Mainline DHT
        print("--- Phase 1: DHT Bootstrap ---")
        t0 = time.monotonic()
        node_count = client.bootstrap()
        bootstrap_ms = (time.monotonic() - t0) * 1000

        if node_count == 0:
            print("[-] Failed to bootstrap into DHT. Check network connectivity.")
            print("    (UDP port may be blocked by firewall)")
            sys.exit(1)

        print(f"[+] Bootstrap completed in {bootstrap_ms:.0f}ms")
        print()

        # Phase 2: Expand routing table
        print("--- Phase 2: Routing Table Expansion ---")
        t0 = time.monotonic()
        total = client.expand_table(rounds=2)
        expand_ms = (time.monotonic() - t0) * 1000
        print(f"[+] Expansion completed in {expand_ms:.0f}ms ({total} nodes)")
        print()

        # Phase 3: Search for JBN nodes
        print("--- Phase 3: JBN Node Search ---")
        t0 = time.monotonic()
        peers = client.search_jbn(bootstrap_hash, timeout=args.timeout)
        search_ms = (time.monotonic() - t0) * 1000
        print()

        # Report
        print("=" * 60)
        print("  DHT Health Report")
        print("=" * 60)
        print(f"  Routing table size:  {len(client.routing_table)} nodes")
        print(f"  Bootstrap time:      {bootstrap_ms:.0f}ms")
        print(f"  Search time:         {search_ms:.0f}ms")
        print(f"  JBN nodes found:     {len(peers)}")
        if peers:
            print()
            print("  JBN peers:")
            for ip, port in peers[:20]:
                print(f"    {ip}:{port}")
            if len(peers) > 20:
                print(f"    ... and {len(peers) - 20} more")
        else:
            print()
            print("  No JBN nodes found (expected if no other nodes are running).")
            print("  The DHT itself is healthy -- ready for JBN traffic.")
        print("=" * 60)

    except KeyboardInterrupt:
        print("\n[*] Interrupted")
    finally:
        client.close()


if __name__ == "__main__":
    main()
