#pragma once
// Minimal self-contained test harness; can be swapped for Catch2/doctest later.
#include <cstdio>
#include <functional>
#include <vector>

namespace gtest_lite {
struct Case { const char* name; std::function<void()> fn; };
inline std::vector<Case>& registry() { static std::vector<Case> r; return r; }
inline int& failures() { static int f = 0; return f; }
struct Registrar { Registrar(const char* n, std::function<void()> f) { registry().push_back({n, std::move(f)}); } };
}

#define GENIE_CAT2(a, b) a##b
#define GENIE_CAT(a, b) GENIE_CAT2(a, b)
#define TEST_CASE(name) \
    static void GENIE_CAT(test_fn_, __LINE__)(); \
    static gtest_lite::Registrar GENIE_CAT(test_reg_, __LINE__)(name, GENIE_CAT(test_fn_, __LINE__)); \
    static void GENIE_CAT(test_fn_, __LINE__)()
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "  %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #expr); ++gtest_lite::failures(); } } while (0)
