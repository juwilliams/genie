#include "test_framework.h"

int main()
{
    int failed_cases = 0;
    for (auto& c : gtest_lite::registry()) {
        const int before = gtest_lite::failures();
        c.fn();
        const bool ok = gtest_lite::failures() == before;
        std::printf("[%s] %s\n", ok ? " OK " : "FAIL", c.name);
        failed_cases += ok ? 0 : 1;
    }
    std::printf("%zu tests, %d failed\n", gtest_lite::registry().size(), failed_cases);
    return failed_cases == 0 ? 0 : 1;
}
