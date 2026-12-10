#!/usr/bin/env python3
"""Closed-loop TCP key/value load generator for server.cpp."""
import argparse
import asyncio
import json
import random
import socket
import struct
import time


async def run(args):
    async def connect():
        reader, writer = await asyncio.open_connection("127.0.0.1", args.port)
        writer.get_extra_info("socket").setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        return reader, writer

    connections = await asyncio.gather(*(connect() for _ in range(args.clients)))
    value = b"x" * args.value_bytes
    expected = value if args.mode == "get" else b"K"
    payload = b"" if args.mode == "get" else value
    deadline = None

    async def load(index, reader, writer):
        rng = random.Random(index)
        latencies = []
        while time.monotonic() < deadline:
            start = time.perf_counter_ns()
            writer.write(struct.pack("!I", rng.randrange(args.keys)) + payload)
            await writer.drain()
            if await reader.readexactly(len(expected)) != expected:
                raise RuntimeError("unexpected reply")
            latencies.append(time.perf_counter_ns() - start)
        return latencies

    try:
        ready = await asyncio.gather(*(reader.readexactly(1) for reader, _ in connections))
        if any(byte != b"R" for byte in ready):
            raise RuntimeError("server did not send readiness marker")
        start = time.monotonic()
        deadline = start + args.seconds
        results = await asyncio.gather(*(load(i, *conn) for i, conn in enumerate(connections)))
        elapsed = time.monotonic() - start
        latencies = sorted(ns for group in results for ns in group)
        if not latencies:
            raise RuntimeError("no completed requests")
        return {
            "mode": args.mode, "clients": args.clients, "keys": args.keys,
            "value_bytes": args.value_bytes, "requests": len(latencies),
            "seconds": round(elapsed, 3), "qps": round(len(latencies) / elapsed),
            "p50_us": round(latencies[(len(latencies) - 1) * 50 // 100] / 1000, 1),
            "p99_us": round(latencies[(len(latencies) - 1) * 99 // 100] / 1000, 1),
        }
    finally:
        for _, writer in connections:
            writer.close()
        await asyncio.gather(*(writer.wait_closed() for _, writer in connections),
                             return_exceptions=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", type=int)
    parser.add_argument("clients", type=int)
    parser.add_argument("mode", choices=("get", "put"))
    parser.add_argument("keys", type=int)
    parser.add_argument("value_bytes", type=int)
    parser.add_argument("--seconds", type=float, default=5)
    opts = parser.parse_args()
    if min(opts.port, opts.clients, opts.keys, opts.value_bytes, opts.seconds) <= 0:
        parser.error("parameters must be positive")
    print(json.dumps(asyncio.run(asyncio.wait_for(run(opts), timeout=opts.seconds + 25))))
