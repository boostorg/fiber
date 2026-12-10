# RocksDB TCP benchmark

The server uses ordinary C++ threads, Linux TCP sockets and the RocksDB C++
API. A connection carries one request at a time. The server calls
RocksDB directly from the connection handler. The client checks every
response and prints requests per second and end-to-end p50 and p99 latency.
All connections are accepted before timing starts. GET runs populate and
flush the database before accepting connections.

Build using the headers and shared library of a local RocksDB build. For
example, from the Boost.Fiber repository root:

```sh
ROCKSDB_BUILD=/tmp/fiber-rocks-build
mkdir -p /tmp/fiber-rocks-rpc
c++ -std=c++11 -O2 -pthread -Irocksdb/include examples/rocksdb_rpc/server.cpp \
    -L"$ROCKSDB_BUILD" -Wl,-rpath,"$ROCKSDB_BUILD" -lrocksdb \
    -o /tmp/fiber-rocks-rpc/server
```

Open two terminals. Run the server in the first terminal and wait for
`LISTEN 9527`.

```sh
/tmp/fiber-rocks-rpc/server "$(mktemp -d)/db" 9527 128 get 10000 256
```

Run the client in the second terminal from the repository root.

```sh
python3 examples/rocksdb_rpc/client.py 9527 128 get 10000 256 --seconds 5
```

The server exits after the connections close. To compare with preload, use
the same client command and start the same server binary with a fresh
database path.

```sh
FIBER_WORKERS=4 FIBER_DONOR_TLS=1 \
    LD_PRELOAD=/tmp/boost-fiber-preload/libboost_fiber_preload.so \
    /tmp/fiber-rocks-rpc/server "$(mktemp -d)/db" 9527 128 get 10000 256
```

Change `get` to `put` on both sides for writes with the default RocksDB
write options. Increase the connection count on both sides to sweep
concurrency. The server binds to loopback. A same-host Python client can
saturate its own CPU, so these results include the generator's throughput
ceiling. This workload follows the closed-loop GET/PUT scenario in
[RocksDB issue #11017](https://github.com/meta/rocksdb/issues/11017).
The protocol, native server topology and database settings differ.
