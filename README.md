# C++ Low-Latency Trading Pipeline

A high-frequency trading (HFT) execution pipeline written in **C++20**. Designed for sub-microsecond processing speeds, zero dynamic memory allocations in the hot path, and zero thread contention. 

This repository implements a three-phase pipeline connecting an exchange market data feed to execution routing, using lock-free Single Producer Single Consumer (SPSC) queues and CPU core affinity pinning.

---

## Architecture Overview

The system is split into three distinct execution phases, each pinned to its own physical CPU core to prevent thread context switching and cache invalidation.

```mermaid
graph TD
    subgraph Phase 1: Zero-Copy Ingress
        UDP[Winsock2 UDP Socket] -->|Raw Bytes| Ingress[Zero-Copy ITCH Parser]
        Ingress -->|T0 Timestamp + Message| Q1[(SPSC Queue #1)]
    end
    
    subgraph Phase 2: Strategy Engine
        Q1 -->|Pop Message| Engine[Flat Order Book & OBI Strategy]
        Engine -->|Signal + T0 + T1| Q2[(SPSC Queue #2)]
    end
    
    subgraph Phase 3: Risk & Execution
        Q2 -->|Pop Signal| Risk[Pre-Trade Risk Engine]
        Risk -->|Pass| Formatter[OUCH Formatter]
        Formatter -->|Formatted Bytes| Output[Winsock2 UDP Socket]
        Formatter -->|T_exec - T0| Telemetry[(Telemetry Queue)]
    end
    
    subgraph Monitoring & Telemetry
        Telemetry --> Stats[P50 / P99.99 Console Dashboard]
    end
```

### 1. Phase 1: Zero-Copy Ingress & Parsing
*   **Role**: Listens for raw binary ITCH protocol market data over UDP, records the exact packet arrival timestamp ($T_0$), and parses messages (Add Order, Delete Order, Order Executed).
*   **Optimization**: Directly casts raw byte buffers to packed struct pointers. Zero memory allocation or string copying.
*   **Handoff**: Pushes the normalized struct + $T_0$ into ArrayQueue #1.

### 2. Phase 2: Order Book & Strategy Engine
*   **Role**: Pops ITCH messages from ArrayQueue #1, updates the pre-allocated flat order book, and evaluates trading logic.
*   **Strategy**: Computes the **Order Book Imbalance (OBI)** at the top of the book. If the imbalance exceeds $\pm 0.8$, a buy/sell signal is triggered.
*   **Handoff**: Attaches the decision timestamp ($T_1$) and pushes the signal struct + $T_0$ into ArrayQueue #2.

### 3. Phase 3: Pre-Trade Risk & Execution
*   **Role**: Pops signals from ArrayQueue #2, runs pre-trade checks (max position limits, price bounds, kill switches), formats a binary OUCH order packet, and sends it to the exchange execution port via UDP.
*   **Telemetry**: Records the execution timestamp ($T_{\text{exec}}$) and calculates the end-to-end tick-to-trade latency ($T_{\text{exec}} - T_0$) to track percentiles (P50/P99.99).

---

## Low-Latency Optimizations

*   **Lock-Free Queues**: Utilizes custom SPSC ring buffers implementing `std::atomic` with cache line padding (`alignas(64)`) to eliminate thread lock contention and false sharing.
*   **Zero-Allocation**: No heap allocations (`new`, `malloc`) or container resizing in the hot path. Order records are stored in a flat, pre-allocated hash map utilizing linear probing and tombstones.
*   **Thread Pinning**: Uses the Win32 API `SetThreadAffinityMask` to pin each pipeline thread to its own logical CPU core, preventing OS scheduling overhead.
*   **Winsock2 Spin-Polling**: Utilizes non-blocking UDP sockets to poll for packets directly, avoiding OS sleep/wake cycles.

---

## Prerequisites

*   **C++20 Compiler**: A compiler supporting C++20 standard libraries (LLVM Clang or MSVC).
*   **CMake**: Version 3.15 or higher.
*   **Windows OS**: Uses Win32 APIs for thread pinning and Winsock2 (`ws2_32.lib`) for networking.

*Recommended Compiler toolchain for Windows*: [LLVM MinGW UCRT](https://github.com/mstorsjo/llvm-mingw) (installable via `winget install MartinStorsjo.LLVM-MinGW.UCRT`).

---

## Building and Running

### Build Helper (Windows Batch Script)
A helper script [build.bat](build.bat) is provided to auto-detect LLVM, MinGW, or MSVC, set path configurations, and compile the project (using CMake if available, with a fallback to direct Clang/GCC compilation if not):

```powershell
.\build.bat
```

### Run the Application
Execute the compiled binary:
```powershell
.\low_latency_pipeline.exe
```

---

## Terminal Dashboard Commands

Once running, the application displays a real-time monitoring interface. You can interact with the execution pipeline via keypresses:

*   **`k`**: Trigger the **Global Kill Switch**. This mimics an emergency stop. The Pre-Trade Risk engine will immediately reject all subsequent strategy signals, and the **Rejects (Kill=...)** count will tick up.
*   **`r`**: Reset the Kill Switch, disarming the risk engine and resuming executions.
*   **`q`**: Gracefully stop the exchange simulator and terminate the pipeline threads.
