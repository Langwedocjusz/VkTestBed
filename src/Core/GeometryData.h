#pragma once

#include "OpaqueBuffer.h"
#include "VertexLayout.h"

#include <glm/glm.hpp>

struct GeometrySpec;

/// Aggregate of vertex layout with index type information.
struct GeometryLayout {
    Vertex::Layout VertexLayout;
    VkIndexType    IndexType;
};

bool operator==(const GeometryLayout &lhs, const GeometryLayout &rhs);

/// Axis aligned bounding box
struct AABB {
    glm::vec3 Center;
    glm::vec3 Extent;

    [[nodiscard]] bool IsInView(glm::mat4 mvp) const;
    [[nodiscard]] AABB GetConservativeTransformedAABB(glm::mat4 transform) const;

    [[nodiscard]] AABB MaxWith(AABB other) const;

    [[nodiscard]] std::array<glm::vec3, 8>                     GetVertices() const;
    [[nodiscard]] static std::array<std::array<size_t, 2>, 12> GetEdgesIds();
};

/// Wrapper aroung (owning) buffers for vertex and index data
/// also contains the bounding box and geometry layout.
struct GeometryData {
    GeometryData() = default;
    GeometryData(const GeometrySpec &spec);

    GeometryLayout Layout;
    OpaqueBuffer   VertexData;
    OpaqueBuffer   IndexData;
    size_t         VertexCount;
    size_t         IndexCount;
    AABB           BBox;
};

/// Geometry specification, i.e. minimal information to correctly
/// allocate opaque memory buffers for vertex and index data.
struct GeometrySpec {
    size_t VertCount      = 0;
    size_t VertHeaderSize = 0;
    size_t VertBuffSize   = 0;
    size_t VertAlignment  = 4;
    size_t IdxCount       = 0;
    size_t IdxBuffSize    = 0;
    size_t IdxAlignment   = 4;

    // Builds geometry spec based on vertex size and index type.
    // Assumes vertex alignment is equal to 4.
    template <typename IdxType>
    static constexpr GeometrySpec BuildS(size_t vertSize, size_t vertCount, size_t idxCount, size_t vertHeaderSize = 0)
    {
        static_assert(std::is_same_v<IdxType, uint16_t> || std::is_same_v<IdxType, uint32_t>);

        constexpr auto idxAlignment = []() -> size_t {
            if constexpr (std::is_same_v<IdxType, uint16_t>)
                return 2;
            else
                return 4;
        }();

        return GeometrySpec{
            .VertCount      = vertCount,
            .VertHeaderSize = vertHeaderSize,
            .VertBuffSize   = vertCount * vertSize + vertHeaderSize,
            .VertAlignment  = 4,
            .IdxCount       = idxCount,
            .IdxBuffSize    = idxCount * sizeof(IdxType),
            .IdxAlignment   = idxAlignment,
        };
    }

    // Builds geometry spec based on vertex and index types.
    // Assumes vertex alignment is equal to 4.
    template <typename VertType, typename IdxType>
    static constexpr GeometrySpec BuildV(size_t vertCount, size_t idxCount)
    {
        return BuildS<IdxType>(sizeof(VertType), vertCount, idxCount);
    }
};