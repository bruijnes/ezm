// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
//
// ezm-virtual-probe: reads one EZM Virtual device the way EZM does (VirtualEndpointReader,
// 64-frame blocks at 48 kHz paced by QueryPerformanceCounter) and writes what comes out
// to a WAV file, with the clock bridge's statistics once a second. For checking the
// driver and the reader without EZM's audio device.
//
//   ezm-virtual-probe <device 1..8> <seconds> <out.wav>
#include <ezm/VirtualEndpointReader.h>

#define NOMINMAX
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#pragma comment(lib, "winmm.lib")

namespace {

void writeWav(const char* path, const std::vector<float>& interleaved, int channels, int rate)
{
    FILE* f = std::fopen(path, "wb");
    if (f == nullptr) return;
    const std::uint32_t dataBytes = static_cast<std::uint32_t>(interleaved.size() * sizeof(float));
    const std::uint32_t riffBytes = 36 + dataBytes, fmtBytes = 16, byteRate = static_cast<std::uint32_t>(rate * channels * 4);
    const std::uint16_t format = 3, ch = static_cast<std::uint16_t>(channels), align = static_cast<std::uint16_t>(channels * 4), bits = 32;
    const std::uint32_t sr = static_cast<std::uint32_t>(rate);
    std::fwrite("RIFF", 1, 4, f); std::fwrite(&riffBytes, 4, 1, f); std::fwrite("WAVEfmt ", 1, 8, f);
    std::fwrite(&fmtBytes, 4, 1, f); std::fwrite(&format, 2, 1, f); std::fwrite(&ch, 2, 1, f); std::fwrite(&sr, 4, 1, f);
    std::fwrite(&byteRate, 4, 1, f); std::fwrite(&align, 2, 1, f); std::fwrite(&bits, 2, 1, f);
    std::fwrite("data", 1, 4, f); std::fwrite(&dataBytes, 4, 1, f);
    std::fwrite(interleaved.data(), sizeof(float), interleaved.size(), f);
    std::fclose(f);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 4) {
        std::printf("usage: ezm-virtual-probe <device 1..8> <seconds> <out.wav>\n");
        return 1;
    }
    const int device = std::atoi(argv[1]);
    const double seconds = std::atof(argv[2]);

    HANDLE section = OpenFileMappingW(FILE_MAP_READ, FALSE, EZM_SHARED_NAME_USER);
    const auto* shared = section ? static_cast<const EZM_SHARED*>(MapViewOfFile(section, FILE_MAP_READ, 0, 0, sizeof(EZM_SHARED))) : nullptr;
    if (shared == nullptr || shared->magic != EZM_SHARED_MAGIC) {
        std::printf("EZM Virtual Audio shared memory not found (error %lu)\n", GetLastError());
        return 2;
    }
    std::printf("driver: %u endpoints, ring %u frames, QPC %lld Hz\n", shared->endpointCount, shared->ringFrames,
                static_cast<long long>(shared->qpcFrequency));

    constexpr int rate = 48000, block = 64;
    ezm::VirtualEndpointReader reader;
    reader.prepare(shared, device - 1, rate, block);

    LARGE_INTEGER frequency, start, now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    std::vector<float> left(block), right(block), out;
    out.reserve(static_cast<std::size_t>(seconds * rate * 2 + block * 2));
    const auto blocks = static_cast<long long>(seconds * rate / block);
    long long firstAudioQpc = 0;
    for (long long b = 0; b < blocks; ++b) {
        const double due = static_cast<double>(b) * block / rate; // the engine's ideal block start
        for (;;) {
            QueryPerformanceCounter(&now);
            const double elapsed = static_cast<double>(now.QuadPart - start.QuadPart) / static_cast<double>(frequency.QuadPart);
            if (elapsed >= due) break;
            if (due - elapsed > 0.002) Sleep(1);
        }
        QueryPerformanceCounter(&now);
        float* channels[] = { left.data(), right.data() };
        reader.pull(channels, block, static_cast<double>(now.QuadPart) / static_cast<double>(frequency.QuadPart));
        if (firstAudioQpc == 0)
            for (int i = 0; i < block; ++i)
                if (std::abs(left[static_cast<std::size_t>(i)]) > 1e-3f) {
                    // The engine plays this frame i frames after the block start.
                    firstAudioQpc = now.QuadPart + static_cast<long long>(i) * frequency.QuadPart / rate;
                    std::printf("first audio out at QPC %lld\n", firstAudioQpc);
                    break;
                }
        for (int i = 0; i < block; ++i) {
            out.push_back(left[static_cast<std::size_t>(i)]);
            out.push_back(right[static_cast<std::size_t>(i)]);
        }
        if ((b + 1) % (rate / block) == 0) {
            const auto& c = reader.clock();
            std::printf("%3lld s: streaming %d, %+.1f ppm, fill %.0f / target %.0f frames, underruns %llu, resyncs %llu, overruns %llu\n",
                        (b + 1) * block / rate, reader.streaming() ? 1 : 0, (c.ratio() - 1.0) * 1e6, c.fillFrames(),
                        c.targetFrames(), static_cast<unsigned long long>(c.underruns()),
                        static_cast<unsigned long long>(c.resyncs()), static_cast<unsigned long long>(c.overruns()));
        }
    }
    timeEndPeriod(1);
    writeWav(argv[3], out, 2, rate);
    std::printf("wrote %s\n", argv[3]);
    return 0;
}
