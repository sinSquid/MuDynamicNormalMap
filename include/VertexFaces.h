#pragma once

#include <cstdint>
#include <limits>
#include <numeric>
#include <span>
#include <stdexcept>
#include <vector>

namespace Mus {
    // Stable face order matters: the smoothing sums feed the texture cache key.
    class VertexFaces {
    public:
        void Build(std::size_t vertices, std::span<const std::uint32_t> indices) {
            if (indices.size() % 3 || indices.size() > (std::numeric_limits<std::uint32_t>::max)())
                throw std::invalid_argument("Invalid triangle index count");
            offsets.assign(vertices + 1, 0);
            for (const auto vertex : indices) {
                if (vertex >= vertices) throw std::out_of_range("Invalid triangle vertex");
                ++offsets[std::size_t(vertex) + 1];
            }
            std::partial_sum(offsets.begin(), offsets.end(), offsets.begin());
            faces.resize(indices.size());
            auto cursor = offsets;
            for (std::size_t corner = 0; corner < indices.size(); ++corner)
                faces[cursor[indices[corner]]++] = static_cast<std::uint32_t>(corner / 3);
        }

        bool empty() const { return offsets.size() <= 1; }
        std::span<const std::uint32_t> operator[](std::size_t vertex) const {
            return std::span(faces).subspan(offsets[vertex], offsets[vertex + 1] - offsets[vertex]);
        }

    private:
        std::vector<std::uint32_t> offsets;
        std::vector<std::uint32_t> faces;
    };
}
