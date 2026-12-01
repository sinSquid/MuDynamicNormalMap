#pragma once
#include <compare>
#include <cstdint>

namespace Mus {
    struct TextureMergePriority {
        std::uint64_t materialAndGeometry = 0;
        std::uint64_t localPositions = 0;
        std::uint32_t firstIndex = 0;
        auto operator<=>(const TextureMergePriority&) const = default;
    };

    // Cache provenance is an unordered component set, so overlapping components
    // must be composited in a content-derived order, never scene traversal order.
    template <class Priority>
    inline bool BeforeTextureMerge(std::uint32_t verticesA, const Priority& a,
        std::uint32_t verticesB, const Priority& b) {
        return verticesA != verticesB ? verticesA > verticesB : a < b;
    }
}
