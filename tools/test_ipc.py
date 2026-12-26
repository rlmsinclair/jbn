#!/usr/bin/env python3
"""
IPC test client for jbn-daemon (real or mock).

Connects to the daemon, sends every supported command, prints the
response, and validates the response format.  Useful for verifying
hook/app communication without needing a full runtime.

Usage:
    python3 test_ipc.py                     # Unix socket at default path
    python3 test_ipc.py --tcp --port 16881  # TCP mode
    python3 test_ipc.py --sock /path/to.sock
"""

import argparse
import json
import socket
import struct
import sys
import time

# ---------------------------------------------------------------------------
# Framing (matches core/include/jbn/ipc.h: 4-byte LE length + JSON)
# ---------------------------------------------------------------------------

IPC_HEADER_SIZE = 4
MAX_MSG_SIZE = 65536

DEFAULT_SOCK = "/tmp/jbn_mock.sock"
DEFAULT_TCP_PORT = 16881


def frame_encode(payload: bytes) -> bytes:
    return struct.pack("<I", len(payload)) + payload


def frame_read(sock: socket.socket) -> bytes | None:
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
# Client
# ---------------------------------------------------------------------------

class IPCClient:
    def __init__(self, use_tcp: bool, sock_path: str, tcp_port: int):
        self.use_tcp = use_tcp
        self.sock_path = sock_path
        self.tcp_port = tcp_port
        self.sock: socket.socket | None = None
        self._seq = 1

    def connect(self):
        if self.use_tcp:
            self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            self.sock.connect(("127.0.0.1", self.tcp_port))
            print(f"[+] Connected to TCP 127.0.0.1:{self.tcp_port}")
        else:
            self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.sock.connect(self.sock_path)
            print(f"[+] Connected to {self.sock_path}")

    def close(self):
        if self.sock:
            self.sock.close()
            self.sock = None

    def send_cmd(self, cmd_obj: dict) -> dict | None:
        seq = self._seq
        self._seq += 1
        cmd_obj["seq"] = seq

        payload = json.dumps(cmd_obj).encode("utf-8")
        frame = frame_encode(payload)
        self.sock.sendall(frame)

        data = frame_read(self.sock)
        if data is None:
            return None
        return json.loads(data.decode("utf-8"))

# ---------------------------------------------------------------------------
# Validation
# ---------------------------------------------------------------------------

def validate_response(cmd_name: str, req: dict, resp: dict) -> list[str]:
    """Return a list of issues (empty = pass)."""
    issues: list[str] = []

    if resp is None:
        issues.append("no response received")
        return issues

    if not isinstance(resp, dict):
        issues.append(f"response is not a dict: {type(resp)}")
        return issues

    # Every response must have seq and status
    if "seq" not in resp:
        issues.append("missing 'seq' field")
    elif resp["seq"] != req.get("seq"):
        issues.append(f"seq mismatch: sent {req.get('seq')}, got {resp['seq']}")

    if "status" not in resp:
        issues.append("missing 'status' field")

    # Command-specific checks
    if resp.get("status") == "ok":
        if cmd_name == "status":
            for key in ("dht_nodes", "nat_type", "version"):
                if key not in resp:
                    issues.append(f"status response missing '{key}'")

        elif cmd_name == "room_create":
            if "room_id" not in resp:
                issues.append("room_create response missing 'room_id'")
            elif len(resp["room_id"]) != 40:
                issues.append(f"room_id wrong length: {len(resp['room_id'])} (expected 40 hex chars)")

        elif cmd_name == "room_search":
            if "rooms" not in resp:
                issues.append("room_search response missing 'rooms'")
            elif not isinstance(resp["rooms"], list):
                issues.append("room_search 'rooms' is not a list")

        elif cmd_name == "room_join":
            if "room_id" not in resp:
                issues.append("room_join response missing 'room_id'")

        elif cmd_name == "player_count":
            if "count" not in resp:
                issues.append("player_count response missing 'count'")
            elif not isinstance(resp["count"], int):
                issues.append(f"player_count 'count' is not int: {type(resp['count'])}")

        elif cmd_name == "nat_info":
            for key in ("nat_type", "public_ip", "public_port"):
                if key not in resp:
                    issues.append(f"nat_info response missing '{key}'")

        elif cmd_name == "peers":
            if "peer_count" not in resp:
                issues.append("peers response missing 'peer_count'")

    return issues

# ---------------------------------------------------------------------------
# Test suite
# ---------------------------------------------------------------------------

TEST_COMMANDS = [
    ("status",       {"cmd": "status"}),
    ("room_create",  {"cmd": "room_create", "game": "CUSA03171", "max_players": 4}),
    ("room_search",  {"cmd": "room_search", "game": "CUSA03171"}),
    ("room_join",    {"cmd": "room_join", "room_id": "a" * 40,
                      "host_ip": "198.51.100.10", "host_port": 6882}),
    ("room_leave",   {"cmd": "room_leave"}),
    ("player_count", {"cmd": "player_count", "game": "CUSA03171"}),
    ("nat_info",     {"cmd": "nat_info"}),
    ("peers",        {"cmd": "peers"}),
]


def run_tests(client: IPCClient) -> tuple[int, int]:
    passed = 0
    failed = 0
    created_room_id = None

    for cmd_name, cmd_obj in TEST_COMMANDS:
        # If we just created a room, use its id for the join test
        if cmd_name == "room_join" and created_room_id:
            cmd_obj = dict(cmd_obj)
            cmd_obj["room_id"] = created_room_id

        label = f"[{cmd_name}]"
        print(f"\n{'=' * 60}")
        print(f"  {label}  Sending: {json.dumps(cmd_obj)}")

        t0 = time.monotonic()
        resp = client.send_cmd(cmd_obj)
        elapsed_ms = (time.monotonic() - t0) * 1000

        if resp is None:
            print(f"  {label}  ERROR: no response (connection lost?)")
            failed += 1
            continue

        print(f"  {label}  Response ({elapsed_ms:.1f}ms): {json.dumps(resp, indent=2)}")

        issues = validate_response(cmd_name, {"seq": cmd_obj.get("seq")}, resp)

        if issues:
            for issue in issues:
                print(f"  {label}  FAIL: {issue}")
            failed += 1
        else:
            print(f"  {label}  PASS")
            passed += 1

        # Capture room id from create for later join test
        if cmd_name == "room_create" and resp.get("status") == "ok":
            created_room_id = resp.get("room_id")

    return passed, failed


def main():
    parser = argparse.ArgumentParser(description="IPC test client for jbn-daemon")
    parser.add_argument("--tcp", action="store_true",
                        help="Connect via TCP instead of Unix socket")
    parser.add_argument("--port", type=int, default=DEFAULT_TCP_PORT,
                        help=f"TCP port (default: {DEFAULT_TCP_PORT})")
    parser.add_argument("--sock", type=str, default=DEFAULT_SOCK,
                        help=f"Unix socket path (default: {DEFAULT_SOCK})")
    args = parser.parse_args()

    use_tcp = args.tcp or sys.platform == "win32"

    client = IPCClient(use_tcp, args.sock, args.port)

    try:
        client.connect()
    except (ConnectionRefusedError, FileNotFoundError, OSError) as exc:
        print(f"[-] Cannot connect: {exc}")
        print("    Is jbn-daemon or mock_daemon.py running?")
        sys.exit(1)

    try:
        passed, failed = run_tests(client)
    finally:
        client.close()

    print(f"\n{'=' * 60}")
    total = passed + failed
    print(f"  Results: {passed}/{total} passed, {failed}/{total} failed")
    print(f"{'=' * 60}")
    sys.exit(0 if failed == 0 else 1)


if __name__ == "__main__":
    main()
