#include "RenderObject.h"
#include <catch2/catch_test_macros.hpp>
#include <atomic>
#include <thread>
#include <vector>

TEST_CASE("Render object snapshots model matrices while they change", "[render-object][triangle-mesh]") {
    RenderObject object(nullptr);
    std::atomic<bool> inconsistent{false};
    const auto matrix = [](float scale) {
        return std::vector<float>{scale, 0, 0, 0, 0, scale, 0, 0, 0, 0, scale, 0, 0, 0, 0, 1};
    };
    CHECK_FALSE(object.hasCustomModelMatrix());
    object.setCustomModelMatrix(matrix(2));

    std::thread writer([&] {
        for (int i = 0; i < 10000; ++i) {
            object.setCustomModelMatrix(matrix(i % 2 == 0 ? 2 : 3));
        }
    });
    std::thread reader([&] {
        for (int i = 0; i < 10000; ++i) {
            if (!object.hasCustomModelMatrix()) {
                inconsistent = true;
                break;
            }
            const auto snapshot = object.getCustomModelMatrix();
            if (snapshot.size() != 16 || (snapshot[0] != 2 && snapshot[0] != 3) || snapshot[5] != snapshot[0] ||
                snapshot[10] != snapshot[0] || snapshot[15] != 1) {
                inconsistent = true;
                break;
            }
        }
    });
    writer.join();
    reader.join();
    CHECK_FALSE(inconsistent.load());
}
