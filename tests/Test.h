// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

// Minimal dependency-free test harness.

#include <cmath>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace ezmtest {

struct Case
{
    const char* name;
    std::function<void()> fn;
};

inline std::vector<Case>& registry()
{
    static std::vector<Case> cases;
    return cases;
}

inline int& failures()
{
    static int n = 0;
    return n;
}

struct Registrar
{
    Registrar(const char* name, std::function<void()> fn) { registry().push_back({ name, std::move(fn) }); }
};

inline void fail(const char* file, int line, const std::string& what)
{
    ++failures();
    std::cerr << "  FAILED " << file << ":" << line << ": " << what << "\n";
}

} // namespace ezmtest

#define EZM_CAT2(a, b) a##b
#define EZM_CAT(a, b) EZM_CAT2(a, b)
#define TEST_CASE(name)                                                                       \
    static void EZM_CAT(test_fn_, __LINE__)();                                                \
    static ezmtest::Registrar EZM_CAT(test_reg_, __LINE__)(name, EZM_CAT(test_fn_, __LINE__)); \
    static void EZM_CAT(test_fn_, __LINE__)()

#define CHECK(expr) \
    do { if (!(expr)) ezmtest::fail(__FILE__, __LINE__, #expr); } while (0)

#define CHECK_NEAR(a, b, eps)                                                                            \
    do {                                                                                                 \
        const double va_ = (a), vb_ = (b);                                                               \
        if (std::abs(va_ - vb_) > (eps))                                                                 \
            ezmtest::fail(__FILE__, __LINE__, #a " ~= " #b " (" + std::to_string(va_) + " vs " + std::to_string(vb_) + ")"); \
    } while (0)
