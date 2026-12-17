#include "TavIndex.h"
#include "TavIndexInterface.h"

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <vector>

namespace {

/// Writes the bit codes of a TAV body, mirroring the format notes in TavIndex.h.
class TavWriter {
  public:
    void absent() { put(0b00, 2); }

    void leaf(int depth) {
        put(0b01, 2);
        put(static_cast<uint32_t>(depth), 5);
    }

    void mixed() { put(0b10, 2); }

    void reserved() { put(0b11, 2); }

    std::vector<uint8_t> finish(int minZoom, int maxZoom, int32_t crs = 3857) {
        const auto c = static_cast<uint32_t>(crs);
        std::vector<uint8_t> out = {'T', 'A', 'V', '1',
                                    static_cast<uint8_t>(minZoom),
                                    static_cast<uint8_t>(maxZoom),
                                    0,
                                    0,
                                    static_cast<uint8_t>(c & 0xFF),
                                    static_cast<uint8_t>((c >> 8) & 0xFF),
                                    static_cast<uint8_t>((c >> 16) & 0xFF),
                                    static_cast<uint8_t>((c >> 24) & 0xFF)};
        for (size_t i = 0; i < bits.size(); i += 8) {
            uint8_t byte = 0;
            size_t n = 0;
            for (; n < 8 && i + n < bits.size(); n++) {
                byte = static_cast<uint8_t>((byte << 1) | bits[i + n]);
            }
            byte = static_cast<uint8_t>(byte << (8 - n));
            out.push_back(byte);
        }
        return out;
    }

  private:
    void put(uint32_t value, int n) {
        for (int i = n - 1; i >= 0; i--) {
            bits.push_back((value >> i) & 1);
        }
    }

    std::vector<uint8_t> bits;
};

std::shared_ptr<TavIndex> parse(const std::vector<uint8_t> &bytes) {
    return TavIndex::parse(bytes.data(), bytes.size());
}

} // namespace

TEST_CASE("TavIndex: a single leaf covers the whole world to its depth") {
    TavWriter w;
    w.leaf(5);
    auto index = parse(w.finish(0, 5));
    REQUIRE(index != nullptr);

    CHECK(index->isAvailable(0, 0, 0));
    CHECK(index->isAvailable(3, 7, 5));
    CHECK(index->isAvailable(31, 31, 5));
    // Nothing exists past the depth the leaf declares.
    CHECK_FALSE(index->isAvailable(0, 0, 6));
}

TEST_CASE("TavIndex: an absent root means nothing is available") {
    TavWriter w;
    w.absent();
    auto index = parse(w.finish(0, 4));
    REQUIRE(index != nullptr);
    CHECK_FALSE(index->isAvailable(0, 0, 0));
    CHECK_FALSE(index->isAvailable(1, 1, 2));
}

TEST_CASE("TavIndex: depth varies by quadrant") {
    // Root is mixed; its four z1 quadrants go to different depths.
    // Children order is (0,0) (1,0) (0,1) (1,1).
    TavWriter w;
    w.mixed();
    w.leaf(8);   // north-west, deep
    w.leaf(3);   // north-east, shallow
    w.absent();  // south-west, nothing at all
    w.leaf(3);   // south-east
    auto index = parse(w.finish(0, 8));
    REQUIRE(index != nullptr);
    CHECK(index->getNodeCount() == 5);

    // The root tile itself exists, because a mixed node is a present tile.
    CHECK(index->isAvailable(0, 0, 0));

    // North-west quadrant reaches z8.
    CHECK(index->isAvailable(0, 0, 1));
    CHECK(index->isAvailable(0, 0, 8));
    CHECK(index->isAvailable(127, 127, 8));

    // North-east stops at z3, so a z8 tile there does not exist.
    CHECK(index->isAvailable(1, 0, 1));
    CHECK(index->isAvailable(7, 3, 3)); // z3 runs 0..7, so this is the deepest north-east tile
    CHECK_FALSE(index->isAvailable(128, 0, 8));

    // South-west has nothing, not even its own z1 tile.
    CHECK_FALSE(index->isAvailable(0, 1, 1));
    CHECK_FALSE(index->isAvailable(0, 8, 4));

    // South-east matches its sibling's depth.
    CHECK(index->isAvailable(1, 1, 1));
    CHECK_FALSE(index->isAvailable(255, 255, 8));
}

TEST_CASE("TavIndex: nesting picks the right child at every level") {
    // z0 mixed -> its (1,1) child mixed -> that one's (0,1) child is the only deep one.
    TavWriter w;
    w.mixed();
    w.leaf(1);
    w.leaf(1);
    w.leaf(1);
    w.mixed();  // z1 tile (1,1)
    w.leaf(2);
    w.leaf(2);
    w.leaf(9); // z2 tile (2,3)
    w.leaf(2);
    auto index = parse(w.finish(0, 9));
    REQUIRE(index != nullptr);

    CHECK(index->isAvailable(2, 3, 2));
    CHECK(index->isAvailable(2 << 7, 3 << 7, 9));
    // Its siblings stop at z2.
    CHECK_FALSE(index->isAvailable(3 << 7, 3 << 7, 9));
    CHECK(index->isAvailable(3, 3, 2));
}

TEST_CASE("TavIndex: out of range coordinates are not available") {
    TavWriter w;
    w.leaf(6);
    auto index = parse(w.finish(0, 6));
    REQUIRE(index != nullptr);
    CHECK_FALSE(index->isAvailable(-1, 0, 3));
    CHECK_FALSE(index->isAvailable(0, -1, 3));
    CHECK_FALSE(index->isAvailable(8, 0, 3));  // z3 only has 0..7
    CHECK_FALSE(index->isAvailable(0, 8, 3));
}

TEST_CASE("TavIndex: rejects files it cannot trust") {
    TavWriter w;
    w.leaf(4);
    auto good = w.finish(0, 4);

    SECTION("bad magic") {
        auto bytes = good;
        bytes[0] = 'X';
        CHECK(parse(bytes) == nullptr);
    }
    SECTION("truncated header") {
        std::vector<uint8_t> bytes(good.begin(), good.begin() + 5);
        CHECK(parse(bytes) == nullptr);
    }
    SECTION("no crs") {
        auto bytes = good;
        bytes[8] = bytes[9] = bytes[10] = bytes[11] = 0;
        CHECK(parse(bytes) == nullptr);
    }
    SECTION("flags or reserved set") {
        auto bytes = good;
        bytes[6] = 1;
        CHECK(parse(bytes) == nullptr);
        bytes[6] = 0;
        bytes[7] = 1;
        CHECK(parse(bytes) == nullptr);
    }
    SECTION("body runs out mid-node") {
        TavWriter t;
        t.mixed(); // promises four children that never arrive
        CHECK(parse(t.finish(0, 4)) == nullptr);
    }
    SECTION("a leaf claiming depth 31") {
        // 31 is how the reader marks an absent subtree internally, and maxZoom is capped at 30, so
        // no valid file can put it on a leaf. Accepting one would read as "absent" instead.
        TavWriter t;
        t.leaf(31);
        CHECK(parse(t.finish(0, 4)) == nullptr);
    }
    SECTION("a leaf shallower than its own level") {
        // The spec has this as a MUST: a leaf claims presence from its own level downwards, so a
        // depth above it is the only thing it can mean. Below is a second way of writing an absent
        // subtree, which is how it used to be read.
        TavWriter t;
        t.mixed();
        t.leaf(0); // sits at level 1
        t.leaf(4);
        t.leaf(4);
        t.leaf(4);
        CHECK(parse(t.finish(0, 4)) == nullptr);

        TavWriter ok;
        ok.mixed();
        ok.leaf(1); // its own level, which is allowed
        ok.leaf(4);
        ok.leaf(4);
        ok.leaf(4);
        CHECK(parse(ok.finish(0, 4)) != nullptr);
    }
    SECTION("a leaf deeper than the header allows") {
        TavWriter t;
        t.leaf(20);
        CHECK(parse(t.finish(0, 4)) == nullptr);
    }
    SECTION("reserved code") {
        TavWriter t;
        t.reserved();
        CHECK(parse(t.finish(0, 4)) == nullptr);
    }
    SECTION("implausible zoom range") {
        auto bytes = good;
        bytes[5] = 40;
        CHECK(parse(bytes) == nullptr);
        bytes[4] = 30;
        bytes[5] = 4;
        CHECK(parse(bytes) == nullptr);
    }
    SECTION("null buffer") { CHECK(TavIndex::parse(nullptr, 0) == nullptr); }
}

TEST_CASE("TavIndex: a deep region inside a shallow world") {
    // The shape this format exists for: the world to z12, one quadrant of it to z17.
    TavWriter w;
    w.mixed();
    w.leaf(12);
    w.leaf(12);
    w.leaf(12);
    w.mixed();
    w.leaf(12);
    w.leaf(17);
    w.leaf(12);
    w.leaf(12);
    auto index = parse(w.finish(0, 17));
    REQUIRE(index != nullptr);

    // Everywhere has z12.
    CHECK(index->isAvailable(0, 0, 12));
    CHECK(index->isAvailable((1 << 12) - 1, (1 << 12) - 1, 12));
    // Only the one z2 tile (3, 2) goes deeper.
    CHECK(index->isAvailable(3 << 15, 2 << 15, 17));
    CHECK_FALSE(index->isAvailable(0, 0, 17));
    CHECK_FALSE(index->isAvailable(2 << 15, 2 << 15, 17));
}

TEST_CASE("TavIndex: the spec's conformance vector") {
    // The twelve bytes written out in maps-core/docs/tav/SPEC.md, with the answers it requires.
    // The Python codec in docs/tav/tools writes exactly these bytes, so this is what keeps the two
    // implementations describing the same format.
    const std::vector<uint8_t> bytes = {0x54, 0x41, 0x56, 0x31, 0x00, 0x05, 0x00, 0x00,
                                        0x11, 0x0F, 0x00, 0x00, 0x91, 0x25, 0x11, 0x00};

    auto index = TavIndex::parse(bytes.data(), bytes.size());
    REQUIRE(index != nullptr);
    CHECK(index->minZoom() == 0);
    CHECK(index->maxZoom() == 5);
    CHECK(index->crs() == 3857);

    CHECK(index->isAvailable(0, 0, 0));    // the world exists
    CHECK(index->isAvailable(3, 3, 2));    // south-east quadrant, present to z2
    CHECK(index->isAvailable(31, 7, 5));   // north-east quadrant, the only one reaching z5
    CHECK_FALSE(index->isAvailable(0, 0, 5));   // north-west stops at z2
    CHECK_FALSE(index->isAvailable(0, 1, 1));   // south-west holds nothing at all
    CHECK_FALSE(index->isAvailable(0, 2, 2));   // nor anything below it
}

TEST_CASE("TavIndexInterface: parses from bytes, for layers built without a style json") {
    TavWriter w;
    w.mixed();
    w.leaf(12);
    w.leaf(12);
    w.leaf(12);
    w.leaf(17);
    const auto bytes = w.finish(0, 17);

    auto index = TavIndexInterface::parse(::djinni::DataRef(std::string(bytes.begin(), bytes.end())));
    REQUIRE(index != nullptr);
    CHECK(index->minZoom() == 0);
    CHECK(index->maxZoom() == 17);
    CHECK(index->isAvailable(0, 0, 12));
    CHECK(index->isAvailable((1 << 17) - 1, (1 << 17) - 1, 17)); // the deep south-east quadrant
    CHECK_FALSE(index->isAvailable(0, 0, 17));

    const std::vector<uint8_t> notTav = {'N', 'O', 'P', 'E', 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(TavIndexInterface::parse(::djinni::DataRef(std::string(notTav.begin(), notTav.end()))) == nullptr);
}
