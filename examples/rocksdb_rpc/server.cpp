// Distributed under the Boost Software License, Version 1.0.
#include <rocksdb/db.h>
#include <rocksdb/options.h>

#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace {
class descriptor {
    int fd_;
public:
    explicit descriptor(int fd) : fd_(fd) {
        if (fd < 0) throw std::system_error(errno, std::generic_category());
    }
    ~descriptor() { ::close(fd_); }
    descriptor(const descriptor&) = delete;
    int get() const { return fd_; }
};

void check(const rocksdb::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}

void check_socket(ssize_t result) {
    if (result < 0) throw std::system_error(errno, std::generic_category());
}

bool receive(int fd, void* buffer, size_t size) {
    auto* bytes = static_cast<char*>(buffer);
    size_t read = 0;
    while (read < size) {
        ssize_t result = ::read(fd, bytes + read, size - read);
        if (!result && !read) return false;
        if (!result) throw std::runtime_error("truncated request");
        if (result < 0 && errno == EINTR) continue;
        check_socket(result);
        read += result;
    }
    return true;
}

void reply(int fd, const std::string& value) {
    size_t sent = 0;
    while (sent < value.size()) {
        ssize_t result = ::write(fd, value.data() + sent, value.size() - sent);
        if (result < 0 && errno == EINTR) continue;
        check_socket(result);
        if (!result) throw std::runtime_error("write returned zero");
        sent += result;
    }
}
}

int main(int argc, char** argv) try {
    if (argc != 7 || (std::strcmp(argv[4], "get") && std::strcmp(argv[4], "put"))) {
        std::cerr << "usage: server DB_PATH PORT CLIENTS get|put KEYS VALUE_BYTES\n";
        return 2;
    }
    int port = std::stoi(argv[2]);
    int clients = std::stoi(argv[3]);
    bool get = std::strcmp(argv[4], "get") == 0;
    int keys = std::stoi(argv[5]);
    int size = std::stoi(argv[6]);
    if (port < 0 || port > 65535 || clients <= 0 || clients > 10000 ||
        keys <= 0 || size <= 0 || size > 1024 * 1024)
        throw std::invalid_argument("port, clients, keys or value size out of range");

    // A disconnected client should fail its handler, not terminate the server.
    if (std::signal(SIGPIPE, SIG_IGN) == SIG_ERR) check_socket(-1);

    rocksdb::Options options;
    options.create_if_missing = true;
    options.error_if_exists = true;
    options.compression = rocksdb::kNoCompression;
    rocksdb::DB* raw = nullptr;
    check(rocksdb::DB::Open(options, argv[1], &raw));
    std::unique_ptr<rocksdb::DB> db(raw);
    if (get) {
        std::string value(size, 'x');
        for (int i = 0; i < keys; ++i)
            check(db->Put(rocksdb::WriteOptions(), std::to_string(i), value));
        check(db->Flush(rocksdb::FlushOptions()));
    }

    descriptor listener(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    check_socket(::bind(listener.get(), reinterpret_cast<sockaddr*>(&address), sizeof(address)));
    check_socket(::listen(listener.get(), clients));
    socklen_t address_size = sizeof(address);
    check_socket(::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&address), &address_size));
    std::cout << "LISTEN " << ntohs(address.sin_port) << std::endl;

    // Accept all connections before releasing the load generator. Plain
    // blocking accept stays outside the timed interval in both modes.
    std::vector<std::unique_ptr<descriptor>> sockets;
    std::vector<std::thread> threads;
    sockets.reserve(clients);
    threads.reserve(clients);
    for (int i = 0; i < clients; ++i) {
        std::unique_ptr<descriptor> socket(new descriptor(::accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC)));
        int enabled = 1;
        check_socket(::setsockopt(socket->get(), IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)));
        sockets.push_back(std::move(socket));
    }

    std::atomic<bool> failed{false};
    try {
        for (auto& socket : sockets) {
            int fd = socket->get();
            threads.emplace_back([&, fd] {
                try {
                    // A client starts its measured interval only after receiving this byte.
                    reply(fd, "R");
                    std::string value(get ? 0 : size, '\0');
                    uint32_t wire_key;
                    while (receive(fd, &wire_key, sizeof(wire_key))) {
                        auto key = ntohl(wire_key);
                        if (key >= static_cast<uint32_t>(keys)) throw std::runtime_error("key out of range");
                        if (get) {
                            check(db->Get(rocksdb::ReadOptions(), std::to_string(key), &value));
                            if (value.size() != static_cast<size_t>(size))
                                throw std::runtime_error("invalid value size");
                            reply(fd, value);
                        } else {
                            if (!receive(fd, &value[0], value.size()))
                                throw std::runtime_error("missing value");
                            check(db->Put(rocksdb::WriteOptions(), std::to_string(key), value));
                            reply(fd, "K");
                        }
                    }
                } catch (const std::exception& e) {
                    failed = true;
                    std::cerr << e.what() << std::endl;
                    ::shutdown(fd, SHUT_RDWR);
                }
            });
        }
    } catch (...) {
        for (auto& socket : sockets) ::shutdown(socket->get(), SHUT_RDWR);
        for (auto& thread : threads) thread.join();
        throw;
    }
    for (auto& thread : threads) thread.join();
    return failed ? 1 : 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
