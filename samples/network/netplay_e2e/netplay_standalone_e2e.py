#!/usr/bin/env python3
"""Check rollback between an ordinary RetroArch host and the static-library client."""

import math
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time

from netplay_e2e import SETTLE, free_port, read_log, write_config


def check(stock, core, client):
    with tempfile.TemporaryDirectory(prefix="netplay_standalone_") as scratch:
        directory = Path(scratch)
        port = free_port(socket.SOCK_STREAM)
        gamepad = free_port(socket.SOCK_DGRAM)
        cfg = write_config(scratch, "host", {
            # A Cocoa window may receive mouse events even with null video.
            "input_driver": "cocoa" if sys.platform == "darwin" else "null",
            "netplay_analog_joypads": "true",
            "netplay_nat_traversal": "false",
            "network_remote_enable": "true",
            "network_remote_enable_user_p1": "true",
            "network_remote_base_port": str(gamepad),
        })
        host_frames = directory / "host-frames.txt"
        client_frames = directory / "client-frames.txt"
        host_log = directory / "host.txt"
        client_log = directory / "client.txt"
        processes = []

        try:
            processes.append(subprocess.Popen([
                stock, "-v", "-c", cfg, "-L", core, "--host", "--port", str(port),
                "--log-file", str(host_log),
            ], env=dict(os.environ, NETPLAY_E2E_LOG=str(host_frames),
                        NETPLAY_E2E_PACE_MS="9"),
                stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT))
            host = processes[0]
            deadline = time.monotonic() + 10
            while host.poll() is None and time.monotonic() < deadline:
                if host_frames.exists() and host_frames.stat().st_size:
                    break
                time.sleep(0.02)
            else:
                raise RuntimeError("stock RetroArch host never started the test core")

            with client_log.open("w") as output:
                processes.append(subprocess.Popen([client, "127.0.0.1", str(port)],
                    env=dict(os.environ, NETPLAY_E2E_LOG=str(client_frames),
                             NETPLAY_E2E_PACE_MS="3"),
                    stdout=output, stderr=subprocess.STDOUT))

            peer = processes[1]
            started = time.monotonic()
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as pad:
                while peer.poll() is None and host.poll() is None:
                    elapsed = time.monotonic() - started
                    if elapsed > 25:
                        raise RuntimeError("standalone client did not finish its session")
                    x = int(math.sin(elapsed * 9) * 18000)
                    pad.sendto(struct.pack("<iiiiH2x", 0, 5, 0, 0, x & 0xffff),
                               ("127.0.0.1", gamepad))
                    time.sleep(0.02)
            if peer.returncode != 0 or host.returncode is not None:
                raise RuntimeError("a peer quit before completing the session")

            host_states, _, _ = read_log(host_frames)
            client_states, _, client_order = read_log(client_frames)
            start = min(client_order) + SETTLE if client_order else 0
            end = min(max(host_states, default=0), max(client_states, default=0)) - 60
            frames = sorted(n for n in client_states if start <= n <= end and n in host_states)
            moved = sum(host_states[n][0] != 0 for n in frames)
            if len(frames) < 300 or moved < len(frames) // 2:
                raise RuntimeError("too few synchronized frames or the host did not see player two")
            differing = [n for n in frames if host_states[n][2] != client_states[n][2]]
            if differing:
                raise RuntimeError(f"core state diverged at frame {differing[0]}")

            for line in client_log.read_text().splitlines():
                if line.startswith("Played "):
                    print(line)
                    break
            print(f"PASS standalone netplay: {len(frames)} matching frames, "
                  f"player two input on {moved} frames")
        except RuntimeError:
            for log in (host_log, client_log):
                if log.exists():
                    print(f"{log.name}:\n" + "\n".join(log.read_text().splitlines()[-20:]),
                          file=sys.stderr)
            raise
        finally:
            for process in processes:
                if process.poll() is None:
                    process.kill()
                process.wait()


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit("Usage: netplay_standalone_e2e.py STOCK_RETROARCH TEST_CORE STANDALONE_CLIENT")
    try:
        check(*(str(Path(path).resolve()) for path in sys.argv[1:]))
    except RuntimeError as error:
        sys.exit(str(error))
