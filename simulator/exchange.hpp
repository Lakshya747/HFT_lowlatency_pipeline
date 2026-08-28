#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdint>
#include <thread>
#include <atomic>
#include <cstring>
#include <chrono>
#include "../protocol/itch.hpp"
#include "../protocol/ouch.hpp"

namespace Simulator {

class ExchangeSimulator {
private:
    std::atomic<bool> running{false};
    std::thread worker_thread;
    SOCKET itch_socket = INVALID_SOCKET;
    SOCKET ouch_socket = INVALID_SOCKET;
    sockaddr_in ingress_addr{}; // Address to send ITCH packets (127.0.0.1:10001)

    uint64_t next_order_id = 1000;

    void run_loop() {
        char recv_buffer[1024];
        int addr_len = sizeof(sockaddr_in);
        sockaddr_in client_addr{};

        // Configure ouch_socket as non-blocking
        u_long mode = 1;
        ioctlsocket(ouch_socket, FIONBIO, &mode);

        int tick_counter = 0;
        const char* symbols[4] = { "AAPL    ", "MSFT    ", "TSLA    ", "GOOG    " };

        while (running.load(std::memory_order_relaxed)) {
            // 1. Listen for incoming client OUCH orders
            int bytes_received = recvfrom(ouch_socket, recv_buffer, sizeof(recv_buffer), 0,
                                          reinterpret_cast<sockaddr*>(&client_addr), &addr_len);
            if (bytes_received >= static_cast<int>(sizeof(OUCH::EnterOrder))) {
                auto* order = reinterpret_cast<OUCH::EnterOrder*>(recv_buffer);

                // Simulate matching engine execution:
                // Send an Execution message ('E') over ITCH for this order
                ITCH::RawOrderExecuted exec_msg{};
                exec_msg.type = 'E';
                std::memcpy(exec_msg.symbol, order->symbol, 8);
                exec_msg.order_id = order->token; // Match token
                exec_msg.price = order->price;
                exec_msg.shares = order->shares;

                sendto(itch_socket, reinterpret_cast<const char*>(&exec_msg), sizeof(exec_msg), 0,
                       reinterpret_cast<const sockaddr*>(&ingress_addr), sizeof(ingress_addr));
            }

            // 2. Generate background market feed updates to simulate order book fluctuations
            std::this_thread::sleep_for(std::chrono::microseconds(100)); // tight loop but with a brief yield
            tick_counter++;

            // Every 1 ms, publish a simulated ITCH event
            if (tick_counter % 10 == 0) {
                int event_idx = tick_counter / 10;
                int phase = event_idx % 3;
                const char* sym = symbols[event_idx % 4];

                if (phase == 0) {
                    // Publish Add Order message to build imbalance
                    ITCH::RawAddOrder add_msg{};
                    add_msg.type = 'A';
                    std::memcpy(add_msg.symbol, sym, 8);
                    add_msg.order_id = next_order_id++;
                    bool is_buy = ((event_idx / 4) % 2 == 0);
                    add_msg.side = is_buy ? 'B' : 'S';
                    add_msg.price = 1500000 + (event_idx % 50) * 100; // ~$150.00 base
                    // Generate strong imbalance (large size on one side, small on the other)
                    bool heavy_buy = ((event_idx / 8) % 2 == 0);
                    if (is_buy) {
                        add_msg.shares = heavy_buy ? 1000 : 100;
                    } else {
                        add_msg.shares = heavy_buy ? 100 : 1000;
                    }

                    sendto(itch_socket, reinterpret_cast<const char*>(&add_msg), sizeof(add_msg), 0,
                           reinterpret_cast<const sockaddr*>(&ingress_addr), sizeof(ingress_addr));
                } 
                else if (phase == 1) {
                    // Publish a Delete Order message
                    ITCH::RawDeleteOrder del_msg{};
                    del_msg.type = 'D';
                    std::memcpy(del_msg.symbol, sym, 8);
                    del_msg.order_id = next_order_id - 1;
                    del_msg.shares = 200;

                    sendto(itch_socket, reinterpret_cast<const char*>(&del_msg), sizeof(del_msg), 0,
                           reinterpret_cast<const sockaddr*>(&ingress_addr), sizeof(ingress_addr));
                } 
                else {
                    // Publish standard Execute Order message (unrelated background executions)
                    ITCH::RawOrderExecuted exec_msg{};
                    exec_msg.type = 'E';
                    std::memcpy(exec_msg.symbol, sym, 8);
                    exec_msg.order_id = next_order_id - 2;
                    exec_msg.price = 1500000;
                    exec_msg.shares = 100;

                    sendto(itch_socket, reinterpret_cast<const char*>(&exec_msg), sizeof(exec_msg), 0,
                           reinterpret_cast<const sockaddr*>(&ingress_addr), sizeof(ingress_addr));
                }
            }
        }
    }

public:
    ExchangeSimulator() = default;

    ~ExchangeSimulator() {
        stop();
    }

    bool start(const char* ingress_ip, int ingress_port, int egress_port) {
        itch_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        ouch_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

        if (itch_socket == INVALID_SOCKET || ouch_socket == INVALID_SOCKET) {
            return false;
        }

        // Configure ingress dest IP/port (Phase 1 ITCH listener)
        ingress_addr.sin_family = AF_INET;
        ingress_addr.sin_port = htons(ingress_port);
        inet_pton(AF_INET, ingress_ip, &ingress_addr.sin_addr);

        // Bind egress port to listen for OUCH orders sent by Phase 3
        sockaddr_in egress_addr{};
        egress_addr.sin_family = AF_INET;
        egress_addr.sin_port = htons(egress_port);
        egress_addr.sin_addr.s_addr = INADDR_ANY;

        if (bind(ouch_socket, reinterpret_cast<const sockaddr*>(&egress_addr), sizeof(egress_addr)) == SOCKET_ERROR) {
            return false;
        }

        running.store(true);
        worker_thread = std::thread(&ExchangeSimulator::run_loop, this);
        return true;
    }

    void stop() {
        if (running.load()) {
            running.store(false);
            if (worker_thread.joinable()) {
                worker_thread.join();
            }
        }
        if (itch_socket != INVALID_SOCKET) {
            closesocket(itch_socket);
            itch_socket = INVALID_SOCKET;
        }
        if (ouch_socket != INVALID_SOCKET) {
            closesocket(ouch_socket);
            ouch_socket = INVALID_SOCKET;
        }
    }
};

} // namespace Simulator
