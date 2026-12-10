// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
//
// ezm-virtual-mic-probe: feeds one "EZM Virtual Mic" the way EZM does (VirtualMicWriter,
// 64-frame blocks at 48 kHz paced by QueryPerformanceCounter, optionally off by a few
// hundred ppm like a real audio interface) with a 1 kHz tone (left -6 dBFS, right
// -12 dBFS), and prints the writer's statistics once a second. For checking the driver's
// capture path without EZM's audio device: record the mic with any Windows app.
//
//   ezm-virtual-mic-probe <mic 1..8> <seconds> [ppm] [tone start, seconds] [trace.bin]
//
// trace.bin: per block the QPC of the block start and the driver's readFrames/stampQpc
// as published (int64 x3), for replaying real timing in tests.
//
// Before the tone starts the mic carries silence; the probe prints the QPC value at
// which the tone's first sample was handed to the writer (for latency measurements).
#define _CRT_SECURE_NO_WARNINGS
#include <ezm/VirtualMicWriter.h>

#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <thread>
#include <vector>

#pragma comment(lib, "winmm.lib")

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::printf("usage: ezm-virtual-mic-probe <mic 1..8> <seconds> [ppm] [tone start, seconds]\n");
        return 1;
    }
    const int mic = std::atoi(argv[1]);
    const double seconds = std::atof(argv[2]);
    const double ppm = argc > 3 ? std::atof(argv[3]) : 0.0;
    const double toneStart = argc > 4 ? std::atof(argv[4]) : 0.0;
    FILE* trace = argc > 5 ? std::fopen(argv[5], "wb") : nullptr;

    HANDLE section = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, EZM_MIC_NAME_USER);
    auto* shared = section ? static_cast<EZM_MIC_SHARED*>(MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(EZM_MIC_SHARED)))
                           : nullptr;
    if (shared == nullptr || shared->magic != EZM_MIC_MAGIC || shared->version != EZM_MIC_VERSION) {
        std::printf("EZM Virtual Mic shared memory not found (error %lu)\n", GetLastError());
        return 2;
    }
    std::printf("driver: %u mics, ring %u frames, QPC %lld Hz\n", shared->micCount, shared->ringFrames,
                static_cast<long long>(shared->qpcFrequency));

    constexpr int rate = 48000, block = 64;
    const double engineRate = rate * (1.0 + ppm * 1e-6); // how fast the "interface" runs in QPC time
    ezm::VirtualMicWriter writer;
    writer.prepare(shared, mic - 1, rate, block);

    LARGE_INTEGER frequency, start, now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    // The audio loop does no I/O (as EZM's audio thread): statistics are printed by another
    // thread, the trace is kept in memory until the end.
    std::vector<float> left(block), right(block);
    std::vector<long long> traceRows;
    if (trace != nullptr) traceRows.reserve(static_cast<std::size_t>(seconds * engineRate / block * 3 + 64));
    std::atomic<long long> second{ 0 };
    std::atomic<bool> done{ false };
    long long toneQpc = 0;
    std::thread printer([&] {
        long long printed = 0;
        while (!done.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            const long long now = second.load();
            if (now == printed) continue;
            printed = now;
            std::printf("%3lld s: streaming %d, %+.1f ppm, lead %.2f ms / target %.2f ms, latency %.2f ms, underruns %llu, resyncs %llu, restarts %llu\n",
                        now, writer.streaming() ? 1 : 0, (writer.ratio() - 1.0) * 1e6, 1000.0 * writer.leadFrames() / rate,
                        1000.0 * writer.targetFrames() / rate, 1000.0 * writer.latency(),
                        static_cast<unsigned long long>(writer.underruns()), static_cast<unsigned long long>(writer.resyncs()),
                        static_cast<unsigned long long>(writer.restarts()));
            std::fflush(stdout);
        }
    });
    const auto blocks = static_cast<long long>(seconds * engineRate / block);
    const auto firstToneSample = static_cast<long long>(toneStart * rate);
    long long sample = 0;
    for (long long b = 0; b < blocks; ++b) {
        const double due = static_cast<double>(b) * block / engineRate; // the engine's ideal block start
        for (;;) {
            QueryPerformanceCounter(&now);
            const double elapsed = static_cast<double>(now.QuadPart - start.QuadPart) / static_cast<double>(frequency.QuadPart);
            if (elapsed >= due) break;
            if (due - elapsed > 0.002) Sleep(1);
        }
        QueryPerformanceCounter(&now);
        for (int i = 0; i < block; ++i, ++sample) {
            float l = 0.0f;
            if (sample >= firstToneSample) {
                if (sample == firstToneSample) toneQpc = now.QuadPart + static_cast<long long>(i) * frequency.QuadPart / rate;
                l = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(sample - firstToneSample) / rate));
            }
            left[static_cast<std::size_t>(i)] = l;
            right[static_cast<std::size_t>(i)] = 0.5f * l;
        }
        if (trace != nullptr) {
            const auto& st = shared->mics[mic - 1];
            traceRows.push_back(now.QuadPart);
            traceRows.push_back(static_cast<long long>(st.readFrames));
            traceRows.push_back(static_cast<long long>(st.stampQpc));
        }
        const float* channels[] = { left.data(), right.data() };
        writer.write(channels, block, static_cast<double>(now.QuadPart) / static_cast<double>(frequency.QuadPart));
        if ((b + 1) % (rate / block) == 0) second.store((b + 1) * block / rate);
    }
    timeEndPeriod(1);
    done.store(true);
    printer.join();
    if (toneQpc != 0) std::printf("tone starts at QPC %lld\n", toneQpc);
    if (trace != nullptr) {
        std::fwrite(traceRows.data(), sizeof(long long), traceRows.size(), trace);
        std::fclose(trace);
    }
    UnmapViewOfFile(shared);
    CloseHandle(section);
    return 0;
}
