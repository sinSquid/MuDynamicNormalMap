#pragma once
#include <cstdint>

namespace Mus {
    // Cache provenance is an unordered component set, so overlapping components
    // must be composited in a content-derived order, never scene traversal order.
    inline bool BeforeTextureMerge(std::uint32_t verticesA, std::uint64_t hashA,
        std::uint32_t verticesB, std::uint64_t hashB) {
        return verticesA != verticesB ? verticesA > verticesB : hashA < hashB;
    }
}
