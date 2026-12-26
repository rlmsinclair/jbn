#!/usr/bin/env python3
"""
Mock jbn-daemon for host-side development and testing.

Listens on Unix socket (or TCP 16881 on Windows) using the same
4-byte LE length-prefixed JSON framing as the real daemon.  Returns
realistic mock data for every IPC command so hooks and apps can be
exercised without a real daemon or PS5.

Usage:
    python3 mock_daemon.py [--tcp] [--port 16881] [--sock /tmp/jbn_mock.sock]
"""

import argparse
import hashlib
import json
import logging
import os
import random
import select
import socket
import struct
import sys
import time
import uuid

# ---------------------------------------------------------------------------
# Constants matching core/include/jbn/config.h
# ---------------------------------------------------------------------------
VERSION_STRING = "0.1.0"
IPC_HEADER_SIZE = 4         # 4-byte LE length prefix
MAX_MSG_SIZE = 65536

DEFAULT_SOCK = "/tmp/jbn_mock.sock"
DEFAULT_TCP_PORT = 16881

NAT_TYPES = ["none", "full_cone", "restricted", "port_restricted", "symmetric"]

SAMPLE_GAMES = {
    "CUSA03171": "Bloodborne",
    "CUSA34777": "Elden Ring Nightreign",
    "CUSA09249": "Demon's Souls",
}

# ---------------------------------------------------------------------------
# Framing helpers (match core/include/jbn/ipc.h)
# ---------------------------------------------------------------------------

def frame_encode(payload: bytes) -> bytes:
    """4-byte LE length prefix + payload."""
    return struct.pack("<I", len(payload)) + payload


def frame_read(sock: socket.socket) -> bytes | None:
    """Read one length-prefixed frame.  Returns None on disconnect."""
    hdr = _recv_exact(sock, IPC_HEADER_SIZE)
    if hdr is None:
        return None
    length = struct.unpack("<I", hdr)[0]
    if length == 0 or length > MAX_MSG_SIZE:
        return None
    return _recv_exact(sock, length)


def _recv_exact(sock: socket.socket, n: int) -> bytes | None:
    buf = b""
    while len(buf) < n:
        try:
            chunk = sock.recv(n - len(buf))
        except (ConnectionResetError, BrokenPipeError, OSError):
            return None
        if not chunk:
            return None
        buf += chunk
    return buf

# ---------------------------------------------------------------------------
# Mock state
# ---------------------------------------------------------------------------

class MockState:
    """Shared mutable state for the mock daemon."""

    def __init__(self):
        self.start_time = time.time()
        self.rooms: dict[str, dict] = {}  # room_id_hex -> room dict
        self.next_seq = 1
        self._dht_nodes = random.randint(80, 350)
        self._nat_type = random.choice(["full_cone", "restricted", "port_restricted"])
        self._public_ip = "198.51.100.{}".format(random.randint(2, 254))
        self._public_port = random.randint(10000, 60000)

    # --- room helpers ---

    def _make_room_id(self) -> str:
        return hashlib.sha1(uuid.uuid4().bytes).hexdigest()

    def _make_node_id(self) -> str:
        return hashlib.sha1(os.urandom(32)).hexdigest()

    def _fake_member(self, is_host: bool = False) -> dict:
        return {
            "node_id": self._make_node_id(),
            "member_id": random.randint(1, 999),
            "is_host": is_host,
            "rtt_ms": random.randint(15, 180),
        }

    # --- command handlers ---

    def handle(self, cmd_obj: dict) -> dict:
        cmd = cmd_obj.get("cmd", "")
        seq = cmd_obj.get("seq", 0)
        handler = getattr(self, "_cmd_" + cmd, None)
        if handler is None:
            return {"seq": seq, "status": "error", "msg": f"unknown command: {cmd}"}
        try:
            return handler(seq, cmd_obj)
        except Exception as exc:
            return {"seq": seq, "status": "error", "msg": str(exc)}

    def _cmd_status(self, seq: int, _obj: dict) -> dict:
        return {
            "seq": seq,
            "status": "ok",
            "dht_nodes": self._dht_nodes + random.randint(-5, 5),
            "nat_type": self._nat_type,
            "version": VERSION_STRING,
            "platform": sys.platform,
            "uptime_s": int(time.time() - self.start_time),
        }

    def _cmd_room_create(self, seq: int, obj: dict) -> dict:
        game = obj.get("game", "CUSA00000")
        max_players = obj.get("max_players", 4)
        password = obj.get("password", "")
        room_id = self._make_room_id()

        host_member = self._fake_member(is_host=True)
        self.rooms[room_id] = {
            "room_id": room_id,
            "game": game,
            "max_players": max_players,
            "password": password,
            "members": [host_member],
            "state": "hosting",
            "created": time.time(),
        }
        logging.info("Room created: %s (game=%s, max=%d)", room_id[:12], game, max_players)
        return {"seq": seq, "status": "ok", "room_id": room_id}

    def _cmd_room_search(self, seq: int, obj: dict) -> dict:
        game = obj.get("game", "CUSA00000")

        # Return 2-3 fake rooms with realistic attributes
        results = []
        for _ in range(random.randint(2, 3)):
            cur = random.randint(1, 4)
            mx = random.choice([4, 6, 8])
            results.append({
                "room_id": self._make_room_id(),
                "host_ip": "198.51.100.{}".format(random.randint(2, 254)),
                "host_port": 6882,
                "cur_players": cur,
                "max_players": mx,
                "flags": 0,
                "region": random.choice([1, 2, 3, 4]),
                "mode": random.randint(0, 3),
                "game": game,
            })

        # Also include any locally hosted rooms for this game
        for rid, room in self.rooms.items():
            if room["game"] == game:
                results.append({
                    "room_id": rid,
                    "host_ip": "127.0.0.1",
                    "host_port": 6882,
                    "cur_players": len(room["members"]),
                    "max_players": room["max_players"],
                    "flags": 0,
                    "region": 1,
                    "mode": 0,
                    "game": game,
                })

        logging.info("Room search: game=%s, found %d rooms", game, len(results))
        return {"seq": seq, "status": "ok", "rooms": results}

    def _cmd_room_join(self, seq: int, obj: dict) -> dict:
        room_id = obj.get("room_id", "")
        host_ip = obj.get("host_ip", "198.51.100.1")
        host_port = obj.get("host_port", 6882)

        # If joining a locally-created room, add to it; otherwise fake it
        if room_id in self.rooms:
            room = self.rooms[room_id]
            new_member = self._fake_member()
            room["members"].append(new_member)
            members = room["members"]
        else:
            # Simulate joining an external room
            members = [
                self._fake_member(is_host=True),
                self._fake_member(),
                self._fake_member(),  # us
            ]

        logging.info("Room join: %s -> %s:%d (%d members)",
                     room_id[:12], host_ip, host_port, len(members))
        return {
            "seq": seq,
            "status": "ok",
            "room_id": room_id,
            "members": members,
        }

    def _cmd_room_leave(self, seq: int, _obj: dict) -> dict:
        logging.info("Room leave")
        return {"seq": seq, "status": "ok"}

    def _cmd_player_count(self, seq: int, obj: dict) -> dict:
        game = obj.get("game", "CUSA00000")
        # Realistic-ish counts: more for popular titles
        base = {"CUSA03171": 45, "CUSA34777": 120, "CUSA09249": 25}
        count = base.get(game, random.randint(0, 20))
        count += random.randint(-10, 10)
        count = max(0, count)
        logging.info("Player count: game=%s, count=%d", game, count)
        return {"seq": seq, "status": "ok", "game": game, "count": count}

    def _cmd_nat_info(self, seq: int, _obj: dict) -> dict:
        return {
            "seq": seq,
            "status": "ok",
            "nat_type": self._nat_type,
            "public_ip": self._public_ip,
            "public_port": self._public_port,
        }

    def _cmd_peers(self, seq: int, _obj: dict) -> dict:
        # Return a small list of fake connected peers
        peer_count = random.randint(0, 6)
        peers = []
        for i in range(peer_count):
            peers.append({
                "node_id": self._make_node_id(),
                "peer_id": i + 1,
                "rtt_ms": random.randint(12, 250),
                "nat_type": random.choice(NAT_TYPES),
                "ip": "198.51.100.{}".format(random.randint(2, 254)),
                "port": 6882,
            })
        return {"seq": seq, "status": "ok", "peer_count": len(peers), "peers": peers}


# ---------------------------------------------------------------------------
# Server
# ---------------------------------------------------------------------------

class MockDaemon:
    def __init__(self, state: MockState, use_tcp: bool = False,
                 sock_path: str = DEFAULT_SOCK, tcp_port: int = DEFAULT_TCP_PORT):
        self.state = state
        self.use_tcp = use_tcp
        self.sock_path = sock_path
        self.tcp_port = tcp_port
        self.listener: socket.socket | None = None
        self.clients: dict[int, socket.socket] = {}  # fd -> socket

    def start(self):
        if self.use_tcp:
            self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            self.listener.bind(("127.0.0.1", self.tcp_port))
            self.listener.listen(8)
            self.listener.setblocking(False)
            logging.info("Mock daemon listening on TCP 127.0.0.1:%d", self.tcp_port)
        else:
            if os.path.exists(self.sock_path):
                os.unlink(self.sock_path)
            self.listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.listener.bind(self.sock_path)
            self.listener.listen(8)
            self.listener.setblocking(False)
            logging.info("Mock daemon listening on %s", self.sock_path)

    def stop(self):
        for fd, sock in list(self.clients.items()):
            sock.close()
        self.clients.clear()
        if self.listener:
            self.listener.close()
            self.listener = None
        if not self.use_tcp and os.path.exists(self.sock_path):
            os.unlink(self.sock_path)

    def run(self):
        self.start()
        try:
            self._loop()
        except KeyboardInterrupt:
            logging.info("Shutting down")
        finally:
            self.stop()

    def _loop(self):
        while True:
            readable = [self.listener] + list(self.clients.values())
            try:
                rlist, _, _ = select.select(readable, [], [], 1.0)
            except (ValueError, OSError):
                # fd became invalid; prune dead clients
                self._prune_dead()
                continue

            for sock in rlist:
                if sock is self.listener:
                    self._accept()
                else:
                    self._handle_client(sock)

    def _accept(self):
        try:
            conn, addr = self.listener.accept()
        except OSError:
            return
        conn.setblocking(True)
        fd = conn.fileno()
        self.clients[fd] = conn
        label = addr if self.use_tcp else "unix"
        logging.info("Client connected (fd=%d, addr=%s)", fd, label)

    def _handle_client(self, sock: socket.socket):
        fd = sock.fileno()
        data = frame_read(sock)
        if data is None:
            logging.info("Client disconnected (fd=%d)", fd)
            sock.close()
            self.clients.pop(fd, None)
            return

        try:
            text = data.decode("utf-8")
            cmd_obj = json.loads(text)
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            logging.warning("Bad JSON from fd=%d: %s", fd, exc)
            return

        logging.debug("  <-- fd=%d %s", fd, text)

        resp = self.state.handle(cmd_obj)
        resp_bytes = json.dumps(resp).encode("utf-8")
        frame = frame_encode(resp_bytes)

        logging.debug("  --> fd=%d %s", fd, json.dumps(resp))

        try:
            sock.sendall(frame)
        except (BrokenPipeError, ConnectionResetError, OSError):
            logging.info("Client write failed (fd=%d), dropping", fd)
            sock.close()
            self.clients.pop(fd, None)

    def _prune_dead(self):
        dead = []
        for fd, sock in self.clients.items():
            try:
                sock.fileno()
            except Exception:
                dead.append(fd)
        for fd in dead:
            self.clients.pop(fd, None)


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------

def main():
    parser = argparse.ArgumentParser(description="Mock jbn-daemon for testing")
    parser.add_argument("--tcp", action="store_true",
                        help="Use TCP instead of Unix socket (required on Windows)")
    parser.add_argument("--port", type=int, default=DEFAULT_TCP_PORT,
                        help=f"TCP port when using --tcp (default: {DEFAULT_TCP_PORT})")
    parser.add_argument("--sock", type=str, default=DEFAULT_SOCK,
                        help=f"Unix socket path (default: {DEFAULT_SOCK})")
    parser.add_argument("-v", "--verbose", action="store_true",
                        help="Enable debug-level logging")
    args = parser.parse_args()

    level = logging.DEBUG if args.verbose else logging.INFO
    logging.basicConfig(
        level=level,
        format="%(asctime)s [mock-daemon] %(levelname)s %(message)s",
        datefmt="%H:%M:%S",
    )

    # Windows lacks AF_UNIX
    use_tcp = args.tcp or sys.platform == "win32"

    state = MockState()
    daemon = MockDaemon(state, use_tcp=use_tcp, sock_path=args.sock, tcp_port=args.port)
    daemon.run()


if __name__ == "__main__":
    main()
