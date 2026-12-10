// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "Test.h"

#include <cstring>

// ezm_tests [substring]: runs only the tests whose name contains it.
int main(int argc, char** argv)
{
    for (const auto& c : ezmtest::registry()) {
        if (argc > 1 && std::strstr(c.name, argv[1]) == nullptr) continue;
        const int before = ezmtest::failures();
        c.fn();
        std::cout << (ezmtest::failures() == before ? "[ ok ] " : "[FAIL] ") << c.name << "\n";
    }
    std::cout << ezmtest::registry().size() << " tests, " << ezmtest::failures() << " failed checks\n";
    return ezmtest::failures() == 0 ? 0 : 1;
}
