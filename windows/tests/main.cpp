#include "check.h"

#include <cstdio>

int main() {
    // Each line shows up as it happens, so a test that hangs is easy to spot.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    int failed = 0;
    for (const auto& test : check::registry()) {
        try {
            test.run();
            std::printf("  ok    %s\n", test.name);
        } catch (const std::exception& error) {
            ++failed;
            std::printf("  FAIL  %s\n        %s\n", test.name, error.what());
        }
    }
    std::printf("\n%zu tests, %d failed\n", check::registry().size(), failed);
    return failed == 0 ? 0 : 1;
}
