#pragma once
#include "VertexFaces.h"
#include <algorithm>
#include <list>

namespace Mus {
    // Each geometry worker has its own small LRU. Only connectivity is reusable:
    // positions, welded groups and all derived normals stay local to the batch.
    class MeshTopologyCache {
    public:
        template<class BuildBoundary>
        void Prepare(std::size_t vertexCount, const std::vector<std::uint32_t>& indices,
            bool needBoundary, VertexFaces& adjacency, std::vector<std::uint8_t>& boundary,
            BuildBoundary buildBoundary) {
            const auto hit = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) {
                return entry.vertexCount == vertexCount && entry.boundary.size() == (needBoundary ? vertexCount : 0)
                    && entry.indices == indices;
            });
            if (hit != entries.end()) {
                entries.splice(entries.begin(), entries, hit);
                adjacency = hit->adjacency;
                boundary = hit->boundary;
                return;
            }
            adjacency.Build(vertexCount, indices);
            boundary.clear();
            if (needBoundary) {
                boundary.resize(vertexCount);
                buildBoundary(boundary);
            }
            // Retained payload: indices, face IDs, offsets, optional boundary flags.
            const auto bytes = (2 * indices.size() + vertexCount + 1) * sizeof(std::uint32_t) + boundary.size();
            if (bytes > byteLimit) return;
            while (entries.size() >= 4 || used + bytes > byteLimit) {
                used -= entries.back().bytes;
                entries.pop_back();
            }
            try {
                entries.push_front({vertexCount, bytes, indices, adjacency, boundary});
                used += bytes;
            } catch (const std::bad_alloc&) {
                // The current geometry already owns its complete result.
            }
        }
    private:
        struct Entry {
            std::size_t vertexCount, bytes;
            std::vector<std::uint32_t> indices;
            VertexFaces adjacency;
            std::vector<std::uint8_t> boundary;
        };
        static constexpr std::size_t byteLimit = 8u * 1024 * 1024;
        std::size_t used = 0;
        std::list<Entry> entries;
    };
}
