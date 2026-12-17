#pragma once

#include <cstddef>
#include <cstdint>

// OwnedBytes contains one complete vertex per element. Keep the original signed
// 16-bit stroke/offset encoding; solid lines omit the two distance fields.
struct SimpleLineVertex {
    float position[2];
    uint32_t packedExtrude[2];
    float styling;
};
static_assert(sizeof(SimpleLineVertex) == 20);
static_assert(offsetof(SimpleLineVertex, packedExtrude) == 8);
static_assert(offsetof(SimpleLineVertex, styling) == 16);

struct SimpleLineVertex3d {
    float position[3];
    uint32_t packedExtrude[3];
    // Float style/side keeps every attribute offset and stride four-byte aligned,
    // including on older Metal devices. All style/side values are exact.
    float styling;
};
static_assert(sizeof(SimpleLineVertex3d) == 28);
static_assert(offsetof(SimpleLineVertex3d, packedExtrude) == 12);
static_assert(offsetof(SimpleLineVertex3d, styling) == 24);

// Full-feature lines retain main's bit-exact stroke/offset packing and distances.
struct PackedLineVertex {
    float position[2];
    uint32_t packedExtrude[2];
    float lengthPrefix;
    float lengthCorrection;
    float styling;
};
static_assert(sizeof(PackedLineVertex) == 28);
static_assert(offsetof(PackedLineVertex, packedExtrude) == 8);
static_assert(offsetof(PackedLineVertex, lengthPrefix) == 16);
static_assert(offsetof(PackedLineVertex, lengthCorrection) == 20);
static_assert(offsetof(PackedLineVertex, styling) == 24);

struct PackedLineVertex3d {
    float position[3];
    uint32_t packedExtrude[3];
    float lengthPrefix;
    float lengthCorrection;
    float styling;
};
static_assert(sizeof(PackedLineVertex3d) == 36);
static_assert(offsetof(PackedLineVertex3d, packedExtrude) == 12);
static_assert(offsetof(PackedLineVertex3d, lengthPrefix) == 24);
static_assert(offsetof(PackedLineVertex3d, lengthCorrection) == 28);
static_assert(offsetof(PackedLineVertex3d, styling) == 32);
