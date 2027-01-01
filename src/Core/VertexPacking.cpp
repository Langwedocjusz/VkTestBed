#include "VertexPacking.h"
#include "Pch.h"

#include "Vassert.h"
#include "VertexLayout.h"

#include "glm/vector_relational.hpp"

#include <cstring>
#include <numbers>

struct PushVertexOffsets {
    uint32_t                  ComponentStride;
    static constexpr uint32_t OffsetPos      = 0;
    static constexpr uint32_t OffsetTexCoord = 3;
    uint32_t                  OffsetNormal;
    uint32_t                  OffsetTangent;
    uint32_t                  OffsetColor;
};

static PushVertexOffsets GetOffsets(const Vertex::PushLayout &layout)
{
    uint32_t stride        = 3;
    uint32_t offsetNormal  = 3;
    uint32_t offsetTangent = 3;
    uint32_t offsetColor   = 3;

    if (layout.HasTexCoord)
    {
        stride        += 2;
        offsetNormal  += 2;
        offsetTangent += 2;
        offsetColor   += 2;
    }

    if (layout.HasNormal)
    {
        stride        += 3;
        offsetTangent += 3;
        offsetColor   += 3;
    }

    if (layout.HasTangent)
    {
        stride      += 4;
        offsetColor += 4;
    }

    if (layout.HasColor)
    {
        stride += 4;
    }

    return PushVertexOffsets{
        .ComponentStride = stride,
        .OffsetNormal    = offsetNormal,
        .OffsetTangent   = offsetTangent,
        .OffsetColor     = offsetColor,
    };
}

template <std::unsigned_integral T>
static T QuantizeNormalized(float value)
{
    vassert(0.0f <= value && value <= 1.0f, "Value must be normalied!");

    const auto maximum = static_cast<float>(std::numeric_limits<T>::max());
    return static_cast<T>(maximum * value);
}

template <std::unsigned_integral T>
static std::array<T, 2> QuantizeVec2(glm::vec2 v)
{
    return {
        QuantizeNormalized<T>(v.x),
        QuantizeNormalized<T>(v.y),
    };
};

template <std::unsigned_integral T>
static std::array<T, 3> QuantizeVec3(glm::vec3 v)
{
    return {
        QuantizeNormalized<T>(v.x),
        QuantizeNormalized<T>(v.y),
        QuantizeNormalized<T>(v.z),
    };
};

template <typename T>
static bool IsNormalized(T v)
{
    bool lower = glm::all(glm::greaterThanEqual(v, T(0.0f)));
    bool upper = glm::all(glm::lessThanEqual(v, T(1.0f)));
    return lower && upper;
}

template <>
bool IsNormalized(float v)
{
    return (0.0f <= v && v <= 1.0f);
}

static glm::vec2 OctahedralMap(glm::vec3 v)
{
    if (std::abs(glm::length(v) - 1.0f) > 0.01f)
    {
        auto message = std::string("Provided vector should be normalized! Instead got:") + std::to_string(v.x) + " " +
                       std::to_string(v.y) + " " + std::to_string(v.z);
        vpanic(message);
    }

    // To catch numeric errors:
    v = glm::normalize(v);

    // Octahedron is a sphere in L1 norm.
    // To project from regular sphere onto it
    // it's enough to divide vector by this norm:
    float l1 = std::abs(v.x) + std::abs(v.y) + std::abs(v.z);
    v        = v / l1;

    // If vector is above xy plane we just project it downwards.
    // It will end up in a square, rotated 45 degrees inscribed
    // in a unit [-1,1] square. If the vector is below we also project
    // it, but then mirror it along the closest edge. In this way we
    // map the octahedron to the full [-1, 1] square.
    glm::vec2 res{v.x, v.y};

    if (v.z < 0.0f)
    {
        // Abs moves all quadrants to upper-right.
        // 1 - (...) and xy-swap then do reflection about the diagonal.
        glm::vec2 wrapped = 1.0f - glm::abs(glm::vec2{res.y, res.x});

        // Now we just need to move the result back to original quadrant:
        glm::vec2 sgn{
            res.x > 0.0f ? 1.0f : -1.0f,
            res.y > 0.0f ? 1.0f : -1.0f,
        };

        res = sgn * wrapped;
    }

    // Normalize results to [0,1]:
    res = 0.5f * res + 0.5f;

    return res;
}

static float RodriguezAngleNormalized(glm::vec3 normal, glm::vec3 tangent)
{
    // Generate referece tangent vector:
    glm::vec3 refTan{};

    // To prevent singularity when normal points towards z:
    if (std::abs(normal.z) > std::abs(normal.x))
        refTan = glm::cross(normal, glm::vec3(1, 0, 0));
    else
        refTan = glm::cross(normal, glm::vec3(0, 0, 1));

    // Get direction orthogonal to both normal and ref tangent:
    glm::vec3 refPerp = glm::cross(normal, refTan);

    // Calculate angle from reference to actual tangent:
    float alongRefTan  = glm::dot(refTan, tangent);
    float alongRefPerp = glm::dot(refPerp, tangent);

    float angle = glm::atan(alongRefPerp, alongRefTan);

    // Make sure the angle is in [0, 2pi):
    const float pi = std::numbers::pi_v<float>;

    if (angle <= 0.0f)
        angle += 2.0f * pi;

    // Normalize to [0,1]:
    angle /= 2.0f * pi;

    return angle;
}

static uint16_t PackUint8sToUint16(uint8_t high, uint8_t low)
{
    return (high << 8) | low;
}

GeometryData VertexPacking::Encode(PrimitiveData &prim, Vertex::Layout vLayout)
{
    // Allocate memory for geometry data:
    auto   vertSize       = Vertex::GetSize(vLayout);
    size_t vertHeaderSize = 0;

    // If using vertex pulling reserve space for vertex buffer header:
    struct VertexHeader {
        glm::vec2 TexCenter;
        glm::vec2 TexExtent;
        glm::vec4 PosCenter;
        glm::vec4 PosExtent;
    };

    if (std::holds_alternative<Vertex::PullLayout>(vLayout))
    {
        vertHeaderSize = sizeof(VertexHeader);
    }

    const auto spec = GeometrySpec::BuildS<uint32_t>(vertSize, prim.VertexCount, prim.IndexCount, vertHeaderSize);

    auto geo = GeometryData(spec);

    // Store metadata:
    geo.Layout = GeometryLayout{
        .VertexLayout = vLayout,
        .IndexType    = VK_INDEX_TYPE_UINT32,
    };

    // Store bounding box - this is kept the same even for
    // compressed layouts that normalzie coords:
    geo.BBox = prim.BBox;

    // Retrieve indices:
    std::memcpy(geo.IndexData.Data, prim.Indices.data(), prim.Indices.size() * sizeof(uint32_t));

    // Repackage vertices based on layout:
    if (auto *layout = std::get_if<Vertex::PushLayout>(&vLayout))
    {
        auto         offsets   = GetOffsets(*layout);
        const size_t compCount = offsets.ComponentStride * prim.VertexCount;

        auto data = new (geo.VertexData.Data) float[compCount];

        for (size_t vertIdx = 0; vertIdx < prim.VertexCount; vertIdx++)
        {
            auto i = offsets.ComponentStride * vertIdx;

            data[i + offsets.OffsetPos + 0] = prim.Positions[vertIdx].x;
            data[i + offsets.OffsetPos + 1] = prim.Positions[vertIdx].y;
            data[i + offsets.OffsetPos + 2] = prim.Positions[vertIdx].z;

            if (layout->HasTexCoord)
            {
                data[i + offsets.OffsetTexCoord + 0] = prim.TexCoords[vertIdx].x;
                data[i + offsets.OffsetTexCoord + 1] = prim.TexCoords[vertIdx].y;
            }

            if (layout->HasNormal)
            {
                data[i + offsets.OffsetNormal + 0] = prim.Normals[vertIdx].x;
                data[i + offsets.OffsetNormal + 1] = prim.Normals[vertIdx].y;
                data[i + offsets.OffsetNormal + 2] = prim.Normals[vertIdx].z;
            }

            if (layout->HasTangent)
            {
                data[i + offsets.OffsetTangent + 0] = prim.Tangents[vertIdx].x;
                data[i + offsets.OffsetTangent + 1] = prim.Tangents[vertIdx].y;
                data[i + offsets.OffsetTangent + 2] = prim.Tangents[vertIdx].z;
                data[i + offsets.OffsetTangent + 3] = prim.Tangents[vertIdx].w;
            }

            if (layout->HasColor)
            {
                data[i + offsets.OffsetColor + 0] = prim.Colors[vertIdx].x;
                data[i + offsets.OffsetColor + 1] = prim.Colors[vertIdx].y;
                data[i + offsets.OffsetColor + 2] = prim.Colors[vertIdx].z;
                data[i + offsets.OffsetColor + 3] = prim.Colors[vertIdx].w;
            }
        }
    }

    else if (auto *layout = std::get_if<Vertex::PullLayout>(&vLayout))
    {
        switch (*layout)
        {
            case Vertex::PullLayout::Naive: {
                // Write header:
                auto header = new (geo.VertexData.Data) VertexHeader;

                header->TexCenter = prim.TexBounds.Center;
                header->TexExtent = prim.TexBounds.Extent;
                header->PosCenter = glm::vec4(prim.BBox.Center, 0.0f);
                header->PosExtent = glm::vec4(prim.BBox.Extent, 0.0f);

                // Write vertex data:
                auto data = new (geo.VertexData.Data + sizeof(VertexHeader)) Vertex::PullNaive[prim.VertexCount];

                for (size_t vertIdx = 0; vertIdx < prim.VertexCount; vertIdx++)
                {
                    data[vertIdx] = Vertex::PullNaive{
                        .Position  = prim.Positions[vertIdx],
                        .TexCoordX = prim.TexCoords[vertIdx].x,
                        .Normal    = prim.Normals[vertIdx],
                        .TexCoordY = prim.TexCoords[vertIdx].y,
                        .Tangent   = prim.Tangents[vertIdx],
                    };
                }

                break;
            }
            case Vertex::PullLayout::Compressed: {
                // Write header:
                auto header = new (geo.VertexData.Data) VertexHeader;

                header->TexCenter = prim.TexBounds.Center;
                header->TexExtent = prim.TexBounds.Extent;
                header->PosCenter = glm::vec4(prim.BBox.Center, 0.0f);
                header->PosExtent = glm::vec4(prim.BBox.Extent, 0.0f);

                // Write vertex data:
                auto data = new (geo.VertexData.Data + sizeof(VertexHeader)) Vertex::PullCompressed[prim.VertexCount];

                for (size_t vertIdx = 0; vertIdx < prim.VertexCount; vertIdx++)
                {
                    glm::vec3 pos      = prim.Positions[vertIdx];
                    glm::vec2 texcoord = prim.TexCoords[vertIdx];
                    glm::vec3 normal   = prim.Normals[vertIdx];
                    glm::vec4 tangent  = prim.Tangents[vertIdx];

                    // Normalize position to [0,1]^3:
                    // TODO: Think if there is a better way to prevent division by zero:
                    pos = pos - prim.BBox.Center;
                    pos = pos / (prim.BBox.Extent + 0.001f);
                    pos = 0.5f * pos + 0.5f;

                    // Normalize texcoords to [0,1]^2:
                    texcoord = texcoord - prim.TexBounds.Center;
                    texcoord = texcoord / (prim.TexBounds.Extent);
                    texcoord = 0.5f * texcoord + 0.5f;

                    // Make sure normal and tangent are not ill-defined:
                    // TODO: This should be already caught by logic in the importer,
                    // not sure how this keeps slipping through...
                    glm::vec3 tan3{tangent};

                    if (glm::length(normal) < 1e-6)
                        normal = glm::vec3(0, -1, 0);

                    if (glm::length(tan3) < 1e-6)
                        tan3 = glm::vec3(1, 0, 0);

                    // Compress normal  with octahedral mapping,
                    // encode tangent with Rodriguez angle:
                    glm::vec2 normal2  = OctahedralMap(normal);
                    float     tanAngle = RodriguezAngleNormalized(normal, tan3);

                    // Do clamp to catch small numerical inaccuracies:
                    pos      = glm::clamp(pos, 0.0f, 1.0f);
                    texcoord = glm::clamp(texcoord, 0.0f, 1.0f);
                    normal2  = glm::clamp(normal2, 0.0f, 1.0f);
                    tanAngle = glm::clamp(tanAngle, 0.0f, 1.0f);

                    // Sanity check - is everything normalized?
                    vassert(IsNormalized(pos));
                    vassert(IsNormalized(texcoord));
                    vassert(IsNormalized(normal2));
                    vassert(IsNormalized(tanAngle));

                    // Quantize to uint16/uint8 and store:
                    auto qPos      = QuantizeVec3<uint16_t>(pos);
                    auto qTexCoord = QuantizeVec2<uint16_t>(texcoord);

                    auto normalU8 = QuantizeVec2<uint8_t>(normal2);
                    auto qNormal  = PackUint8sToUint16(normalU8[0], normalU8[1]);

                    auto tangentU8 = QuantizeNormalized<uint8_t>(tanAngle);
                    auto signU8    = static_cast<uint8_t>(tangent.w > 0.0f);

                    auto qTangent = PackUint8sToUint16(tangentU8, signU8);

                    data[vertIdx] = Vertex::PullCompressed{
                        .Pos      = qPos,
                        .TexCoord = qTexCoord,
                        .Normal   = qNormal,
                        .Tangent  = qTangent,
                    };
                }

                break;
            }
        }
    }

    return geo;
}