#pragma once
#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace Mus {
    struct GPURasterChunk {
        std::uint32_t indicesStart, indicesEnd;
        bool parallelRaster;
    };

    // Classify shader-sized blocks, then coalesce adjacent blocks of the same
    // kind. This bounds wasted wide dispatch lanes to 63 small triangles near
    // a large one without turning alternating inputs into one dispatch per face.
    inline std::vector<GPURasterChunk> PlanGPURasterChunks(std::uint32_t indicesStart,
        std::span<const std::uint8_t> largeTriangles, std::uint32_t maxTrianglesPerChunk) {
        std::vector<GPURasterChunk> result;
        if (largeTriangles.empty() || !maxTrianglesPerChunk) return result;
        maxTrianglesPerChunk = std::min(maxTrianglesPerChunk, 64u * 65535u);
        const auto blockSize = std::min(64u, maxTrianglesPerChunk);
        for (std::uint32_t first = 0; first < largeTriangles.size();) {
            const auto end = std::min<std::uint32_t>(static_cast<std::uint32_t>(largeTriangles.size()), first + blockSize);
            const bool parallel = std::any_of(largeTriangles.begin() + first, largeTriangles.begin() + end,
                [](std::uint8_t large) { return large != 0; });
            const auto beginIndex = indicesStart + first * 3;
            const auto endIndex = indicesStart + end * 3;
            if (!result.empty() && result.back().parallelRaster == parallel &&
                (endIndex - result.back().indicesStart) / 3 <= maxTrianglesPerChunk)
                result.back().indicesEnd = endIndex;
            else
                result.push_back({beginIndex, endIndex, parallel});
            first = end;
        }
        return result;
    }
}
