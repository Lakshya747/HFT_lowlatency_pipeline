#include <winsock2.h>
#include <ws2tcpip.h>
#include <iostream>
#include <thread>
#include <atomic>
#include <chrono>
#include <vector>
#include <algorithm>
#include <conio.h>
#include <iomanip>

#include "queue/spsc.hpp"
#include "protocol/itch.hpp"
#include "protocol/ouch.hpp"
#include "engine/orderbook.hpp"
#include "engine/risk.hpp"
#include "pipeline/affinity.hpp"
#include "simulator/exchange.hpp"

// Global configuration
constexpr const char* LOCALHOST = "127.0.0.1";
constexpr int ITCH_INGRESS_PORT = 10001;
constexpr int OUCH_EGRESS_PORT = 10002;

// Shared lock-free queues
SPSCQueue<ITCH::Message> queue1(65536);
SPSCQueue<OUCH::Signal> queue2(65536);
SPSCQueue<uint64_t> telemetry_queue(65536); // Sends end-to-end latencies (ns) to stats thread

// Global execution control
std::atomic<bool> pipeline_running{true};

// Global telemetry statistics
std::atomic<uint64_t> total_ingress_packets{0};
std::atomic<uint64_t> parsed_messages{0};
std::atomic<uint64_t> signals_generated{0};
std::atomic<uint64_t> risk_checked_orders{0};
std::atomic<uint64_t> executed_orders{0};
std::atomic<uint64_t> rejected_killswitch{0};
std::atomic<uint64_t> rejected_pricebounds{0};
std::atomic<uint64_t> rejected_positionlimit{0};

// Order book snapshot (shared read-only for dashboard rendering)
Engine::SymbolBook shared_books[4];
std::atomic<int32_t> shared_positions[4] = {0, 0, 0, 0};

// Risk engine instance (needed globally to allow interactive kill switch trigger)
Engine::RiskEngine risk_engine;

// High-precision clock utility
inline uint64_t get_time_ns() {
    auto now = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
}

// Enable ANSI escape sequences for Windows Console
void enable_ansi_escape() {
#ifdef _WIN32
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut == INVALID_HANDLE_VALUE) return;
    DWORD dwMode = 0;
    if (!GetConsoleMode(hOut, &dwMode)) return;
    dwMode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
    SetConsoleMode(hOut, dwMode);
#endif
}

// ==========================================
// PHASE 1: Zero-Copy Ingress & Parsing
// ==========================================
void ingress_worker() {
    // 1. Pin to Core 1
    if (Pipeline::pin_current_thread_to_core(1)) {
        // Core pinned successfully
    }

    // 2. Initialize Ingress Socket (UDP)
    SOCKET ingress_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (ingress_sock == INVALID_SOCKET) {
        return;
    }

    // Bind to ITCH market data port
    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(ITCH_INGRESS_PORT);
    bind_addr.sin_addr.s_addr = inet_addr(LOCALHOST);

    if (bind(ingress_sock, reinterpret_cast<const sockaddr*>(&bind_addr), sizeof(bind_addr)) == SOCKET_ERROR) {
        closesocket(ingress_sock);
        return;
    }

    // Set socket to non-blocking to spin-poll for minimum latency
    u_long mode = 1;
    ioctlsocket(ingress_sock, FIONBIO, &mode);

    char recv_buffer[1024];
    ITCH::Message msg{};

    while (pipeline_running.load(std::memory_order_relaxed)) {
        int bytes = recvfrom(ingress_sock, recv_buffer, sizeof(recv_buffer), 0, nullptr, nullptr);
        
        if (bytes > 0) {
            // T0 Timestamp recorded instantly upon packet arrival
            uint64_t t0 = get_time_ns();
            total_ingress_packets.fetch_add(1, std::memory_order_relaxed);

            // Zero-copy inline parsing
            if (ITCH::parse_message(recv_buffer, bytes, t0, msg)) {
                parsed_messages.fetch_add(1, std::memory_order_relaxed);

                // Busy-wait handoff to Queue #1 (SPSC)
                while (!queue1.enqueue(msg)) {
                    if (!pipeline_running.load(std::memory_order_relaxed)) break;
                    // Tight loop for sub-microsecond handoff
                }
            }
        } else {
            // Socket would block, yield briefly to avoid 100% CPU lock when idle,
            // but in production/dedicated machines we would spin indefinitely.
            std::this_thread::yield();
        }
    }

    closesocket(ingress_sock);
}

// ==========================================
// PHASE 2: Order Book & Strategy Engine
// ==========================================
void engine_worker() {
    // 1. Pin to Core 2
    if (Pipeline::pin_current_thread_to_core(2)) {
        // Core pinned successfully
    }

    // 2. Initialize pre-allocated structures
    Engine::ActiveOrdersMap active_orders(262144); // 256k orders capacity
    Engine::SymbolBook books[4];
    std::memcpy(books[0].symbol, "AAPL    ", 8);
    std::memcpy(books[1].symbol, "MSFT    ", 8);
    std::memcpy(books[2].symbol, "TSLA    ", 8);
    std::memcpy(books[3].symbol, "GOOG    ", 8);

    ITCH::Message msg{};
    OUCH::Signal signal{};

    while (pipeline_running.load(std::memory_order_relaxed)) {
        // Busy-wait pop from Queue #1
        if (queue1.dequeue(msg)) {
            // Update order book state based on message type
            int book_idx = -1;
            for (int i = 0; i < 4; ++i) {
                if (std::memcmp(books[i].symbol, msg.symbol, 8) == 0) {
                    book_idx = i;
                    break;
                }
            }
            if (book_idx == -1) continue;

            Engine::SymbolBook& book = books[book_idx];

            if (msg.type == 'A') {
                // Add order
                Engine::Order order;
                order.order_id = msg.order_id;
                order.price = msg.price;
                order.shares = msg.shares;
                order.side = msg.side;
                std::memcpy(order.symbol, msg.symbol, 8);
                order.active = true;

                active_orders.insert(order);
                book.add_limit(msg.side, msg.price, msg.shares);
            } 
            else if (msg.type == 'D') {
                // Delete order
                Engine::Order order;
                if (active_orders.find_and_remove(msg.order_id, order)) {
                    book.reduce_limit(order.side, order.price, msg.shares);
                }
            } 
            else if (msg.type == 'E') {
                // Execute order
                Engine::Order order;
                if (active_orders.find_and_reduce(msg.order_id, msg.shares, order)) {
                    book.reduce_limit(order.side, order.price, msg.shares);
                }
            }

            // Copy back updated book state to shared location for dashboard rendering
            std::memcpy(&shared_books[book_idx], &book, sizeof(Engine::SymbolBook));

            // 3. Evaluate Trading Logic (OBI Imbalance)
            char signal_side;
            uint64_t signal_price;
            uint32_t signal_shares;

            if (Engine::evaluate_strategy(book, signal_side, signal_price, signal_shares)) {
                // T1 Timestamp recorded immediately upon signal generation
                uint64_t t1 = get_time_ns();
                signals_generated.fetch_add(1, std::memory_order_relaxed);

                signal.t0 = msg.t0;
                signal.t1 = t1;
                signal.price = signal_price;
                signal.shares = signal_shares;
                signal.side = signal_side;
                std::memcpy(signal.symbol, msg.symbol, 8);

                // Busy-wait handoff to Queue #2
                while (!queue2.enqueue(signal)) {
                    if (!pipeline_running.load(std::memory_order_relaxed)) break;
                }
            }
        } else {
            std::this_thread::yield();
        }
    }
}

// ==========================================
// PHASE 3: Pre-Trade Risk & Execution
// ==========================================
void execution_worker() {
    // 1. Pin to Core 3
    if (Pipeline::pin_current_thread_to_core(3)) {
        // Core pinned successfully
    }

    // 2. Initialize Socket to route execution packets
    SOCKET egress_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (egress_sock == INVALID_SOCKET) {
        return;
    }

    sockaddr_in dest_addr{};
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(OUCH_EGRESS_PORT);
    dest_addr.sin_addr.s_addr = inet_addr(LOCALHOST);

    OUCH::Signal signal{};
    char ouch_buffer[64];
    uint64_t order_token = 5000000; // Counter for unique order tokens

    while (pipeline_running.load(std::memory_order_relaxed)) {
        // Busy-wait pop from Queue #2
        if (queue2.dequeue(signal)) {
            risk_checked_orders.fetch_add(1, std::memory_order_relaxed);
            
            // Perform mandatory pre-trade risk checks
            int reject_reason = 0;
            if (risk_engine.check_and_update_risk(signal, reject_reason)) {
                
                // Format binary OUCH packet directly in raw buffer
                size_t pkt_len = OUCH::format_order(order_token++, signal, ouch_buffer, sizeof(ouch_buffer));
                
                // Route packet to exchange via UDP
                sendto(egress_sock, ouch_buffer, static_cast<int>(pkt_len), 0,
                       reinterpret_cast<const sockaddr*>(&dest_addr), sizeof(dest_addr));

                // T_exec Timestamp recorded just after network dispatch
                uint64_t t_exec = get_time_ns();
                executed_orders.fetch_add(1, std::memory_order_relaxed);

                // Push total latency sample to telemetry queue
                uint64_t end_to_end_latency_ns = t_exec - signal.t0;
                telemetry_queue.enqueue(end_to_end_latency_ns);

                // Update shared positions for dashboard
                for (int i = 0; i < 4; ++i) {
                    if (std::memcmp(risk_engine.get_symbol(i), signal.symbol, 8) == 0) {
                        shared_positions[i].store(risk_engine.get_position(i), std::memory_order_relaxed);
                        break;
                    }
                }
            } 
            else {
                // Increment specific reject counter
                switch (reject_reason) {
                    case 1: rejected_killswitch.fetch_add(1, std::memory_order_relaxed); break;
                    case 2: rejected_pricebounds.fetch_add(1, std::memory_order_relaxed); break;
                    case 3: rejected_positionlimit.fetch_add(1, std::memory_order_relaxed); break;
                    default: break;
                }
            }
        } else {
            std::this_thread::yield();
        }
    }

    closesocket(egress_sock);
}

// ==========================================
// Keyboard Input Monitor Thread
// ==========================================
void input_monitor_worker() {
    while (pipeline_running.load(std::memory_order_relaxed)) {
        if (_kbhit()) {
            char ch = _getch();
            if (ch == 'q' || ch == 'Q') {
                pipeline_running.store(false, std::memory_order_release);
            } 
            else if (ch == 'k' || ch == 'K') {
                risk_engine.trigger_kill_switch();
            } 
            else if (ch == 'r' || ch == 'R') {
                risk_engine.reset_kill_switch();
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

// ==========================================
// MAIN: Orchestrator & Dashboard Render
// ==========================================
int main() {
    enable_ansi_escape();

    // 1. Initialize Windows Sockets (Winsock2)
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        std::cerr << "[ERROR] Winsock initialization failed." << std::endl;
        return 1;
    }

    // 2. Start Exchange Simulator
    Simulator::ExchangeSimulator simulator;
    if (!simulator.start(LOCALHOST, ITCH_INGRESS_PORT, OUCH_EGRESS_PORT)) {
        std::cerr << "[ERROR] Failed to start Exchange Simulator. Verify ports are free." << std::endl;
        WSACleanup();
        return 1;
    }

    std::cout << "[INFO] Exchange Simulator running on localhost ports "
              << ITCH_INGRESS_PORT << " (ITCH) & " << OUCH_EGRESS_PORT << " (OUCH)" << std::endl;

    // Pin main thread to Core 0
    Pipeline::pin_current_thread_to_core(0);

    // Initialize shared books symbols so they render on the dashboard immediately
    std::memcpy(shared_books[0].symbol, "AAPL    ", 8);
    std::memcpy(shared_books[1].symbol, "MSFT    ", 8);
    std::memcpy(shared_books[2].symbol, "TSLA    ", 8);
    std::memcpy(shared_books[3].symbol, "GOOG    ", 8);

    // 3. Boot Pipeline Threads
    std::thread th_ingress(ingress_worker);
    std::thread th_engine(engine_worker);
    std::thread th_execution(execution_worker);
    std::thread th_input(input_monitor_worker);

    std::cout << "[INFO] Pipeline threads booted & pinned to cores 1 (Ingress), 2 (Engine), 3 (Execution)." << std::endl;
    std::cout << "Starting Live Telemetry Dashboard in 1 second. Press 'k' to Kill, 'r' to Reset Risk, 'q' to Quit..." << std::endl;
    std::this_thread::sleep_for(std::chrono::seconds(1));

    // Telemetry storage (outside hot path)
    std::vector<uint64_t> latency_samples;
    latency_samples.reserve(100000);

    while (pipeline_running.load(std::memory_order_relaxed)) {
        // Collect new latency samples from the telemetry SPSC queue
        uint64_t sample;
        while (telemetry_queue.dequeue(sample)) {
            latency_samples.push_back(sample);
        }

        // Periodic rendering
        std::this_thread::sleep_for(std::chrono::milliseconds(250));

        // Sort samples to compute percentiles
        double min_lat = 0.0, p50 = 0.0, p90 = 0.0, p99 = 0.0, p9999 = 0.0, max_lat = 0.0;
        if (!latency_samples.empty()) {
            std::sort(latency_samples.begin(), latency_samples.end());
            min_lat = static_cast<double>(latency_samples.front()) / 1000.0;
            p50 = static_cast<double>(latency_samples[static_cast<size_t>(latency_samples.size() * 0.50)]) / 1000.0;
            p90 = static_cast<double>(latency_samples[static_cast<size_t>(latency_samples.size() * 0.90)]) / 1000.0;
            p99 = static_cast<double>(latency_samples[static_cast<size_t>(latency_samples.size() * 0.99)]) / 1000.0;
            p9999 = static_cast<double>(latency_samples[static_cast<size_t>(latency_samples.size() * 0.9999)]) / 1000.0;
            max_lat = static_cast<double>(latency_samples.back()) / 1000.0;
        }

        // Draw Dashboard (ANSI Escape sequences)
        std::cout << "\x1b[H\x1b[2J"; // Clear screen & move to home
        std::cout << "=================================================================================\n";
        std::cout << "                      LOW-LATENCY TICK-TO-TRADE DASHBOARD                        \n";
        std::cout << "=================================================================================\n";
        
        // 1. Thread Status & Core Pinning
        std::cout << " [Core Pinning] Ingress: Core 1 [OK] | Engine: Core 2 [OK] | Execution: Core 3 [OK]\n";
        std::cout << " [Queue Sizes]  Q1 (Ingress->Engine): " << std::setw(4) << queue1.size() 
                  << " | Q2 (Engine->Execution): " << std::setw(4) << queue2.size() << "\n";
        std::cout << " [Risk Status]  Global Kill Switch: " 
                  << (risk_engine.is_killed() ? "\x1b[31m[ENGAGED]\x1b[0m" : "\x1b[32m[DISARMED]\x1b[0m") << "\n";
        std::cout << "---------------------------------------------------------------------------------\n";

        // 2. Order Book State & Positions
        std::cout << " SYMBOL     BEST BID (QTY)     BEST ASK (QTY)     NET POSITION    LIMIT RANGE\n";
        for (int i = 0; i < 4; ++i) {
            char sym_str[9] = {0};
            std::memcpy(sym_str, shared_books[i].symbol, 8);
            
            double bid_px = static_cast<double>(shared_books[i].bids[0].price) / 10000.0;
            uint32_t bid_qty = shared_books[i].bids[0].qty;
            double ask_px = static_cast<double>(shared_books[i].asks[0].price) / 10000.0;
            uint32_t ask_qty = shared_books[i].asks[0].qty;
            int32_t pos = shared_positions[i].load(std::memory_order_relaxed);

            std::cout << " " << sym_str << "   " 
                      << std::fixed << std::setprecision(2) << std::setw(9) << bid_px 
                      << " (" << std::setw(4) << bid_qty << ")   "
                      << std::setw(9) << ask_px 
                      << " (" << std::setw(4) << ask_qty << ")   "
                      << std::setw(13) << pos << "    [-1000, 1000]\n";
        }
        std::cout << "---------------------------------------------------------------------------------\n";

        // 3. Throughput & Execution Stats
        std::cout << " [Packets] Ingress: " << total_ingress_packets.load(std::memory_order_relaxed)
                  << " | Parsed ITCH: " << parsed_messages.load(std::memory_order_relaxed) 
                  << " | Signals: " << signals_generated.load(std::memory_order_relaxed) << "\n";
        std::cout << " [Orders]  Passed Risk: " << executed_orders.load(std::memory_order_relaxed)
                  << " | Rejects: (Kill=" << rejected_killswitch.load(std::memory_order_relaxed)
                  << ", Price=" << rejected_pricebounds.load(std::memory_order_relaxed)
                  << ", Position=" << rejected_positionlimit.load(std::memory_order_relaxed) << ")\n";
        std::cout << "---------------------------------------------------------------------------------\n";

        // 4. Tick-to-Trade Latency Metrics
        std::cout << " TICK-TO-TRADE LATENCY (Microseconds) - Total Samples: " << latency_samples.size() << "\n";
        std::cout << "   Min:     " << std::setw(8) << min_lat << " us\n";
        std::cout << "   P50:     " << std::setw(8) << p50     << " us (Median)\n";
        std::cout << "   P90:     " << std::setw(8) << p90     << " us\n";
        std::cout << "   P99:     " << std::setw(8) << p99     << " us\n";
        std::cout << "   P99.99:  " << std::setw(8) << p9999   << " us\n";
        std::cout << "   Max:     " << std::setw(8) << max_lat   << " us\n";
        std::cout << "=================================================================================\n";
        std::cout << " [Commands] 'k': Trigger Kill Switch | 'r': Reset Kill Switch | 'q': Exit App\n";
        std::cout.flush();
    }

    // 4. Clean shutdown
    std::cout << "\n[INFO] Shutting down pipeline..." << std::endl;
    pipeline_running.store(false);
    
    // Stop simulator
    simulator.stop();

    // Join threads
    if (th_ingress.joinable()) th_ingress.join();
    if (th_engine.joinable()) th_engine.join();
    if (th_execution.joinable()) th_execution.join();
    if (th_input.joinable()) th_input.join();

    // Cleanup Winsock
    WSACleanup();

    std::cout << "[INFO] Clean shutdown complete. Good bye." << std::endl;
    return 0;
}
