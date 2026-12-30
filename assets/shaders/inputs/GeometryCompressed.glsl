#extension GL_EXT_buffer_reference : require

#extension GL_EXT_shader_16bit_storage: require
#extension GL_EXT_shader_explicit_arithmetic_types: require

struct Vertex{
    uint16_t PositionX, PositionY, PositionZ;
    uint16_t TexCoordX, TexCoordY;
    uint16_t Normal;
    uint16_t Tangent;
};

struct VertexHeader{
    vec2 TexCenter;
    vec2 TexExtent;
    vec4 PosCenter;
    vec4 PosExtent;
};

layout(buffer_reference, std430) readonly buffer VertexBuffer{
    VertexHeader Header;
	Vertex       Vertices[];
};

const float normUint8  = 1.0 / 255.0;
const float normUint16 = 1.0 / 65535.0;

Vertex GetVertex(VertexBuffer buf, int vertexId)
{
    return buf.Vertices[vertexId];
}

VertexHeader GetVertexHeader(VertexBuffer buf)
{
    return buf.Header;
}

vec3 GetPosition(Vertex vert, VertexHeader header)
{
    vec3 position = normUint16 * vec3(vert.PositionX, vert.PositionY, vert.PositionZ);
    position = 2.0 * position - 1.0;
    position = header.PosExtent.xyz * position + header.PosCenter.xyz;

    return position;
}

vec2 GetTexCoord(Vertex vert, VertexHeader header)
{
    vec2 texcoord = normUint16 * vec2(vert.TexCoordX, vert.TexCoordY);
    texcoord = 2.0 * texcoord - 1.0;
    texcoord = header.TexExtent * texcoord + header.TexCenter;

    return texcoord;
}

vec3 OctahedralDecode(vec2 v2)
{
    // This puts the vector at the proper z position:
    const float l1 = abs(v2.x) + abs(v2.y);
    vec3 v = vec3(v2.x, v2.y, 1.0 - l1);
    
    // We still need to undo the unwrapping in the xy plane:
    //if (v.z < 0.0)
    vec2 sgn = vec2(greaterThanEqual(v.xy, vec2(0)));
    sgn = 2.0 * sgn - 1.0;

    v.xy -= sgn * clamp(-v.z, 0.0, 1.0);
    
    // And project back to sphere by re-normalizing:
    return normalize(v);
}

vec3 GetNormal(Vertex vert)
{
    vec2 normal2 = normUint8 * vec2(vert.Normal >> 8, vert.Normal & 0xFF);
    normal2 = 2.0 * normal2 - 1.0;

    vec3 normal = OctahedralDecode(normal2);

    return normal;
}

vec3 RodriguezDecode(vec3 normal, float tanAngle)
{
    // Reconstruct reference tangent direction:
    vec3 refTan;
    
    if (abs(normal.z) > (normal.x))
        refTan = cross(normal, vec3(1,0,0));
    else
        refTan = cross(normal, vec3(0,0,1));

    // Apply the rodriguez formula:
    vec3 tangent = cos(tanAngle) * refTan  + sin(tanAngle) * cross(normal, refTan);

    return tangent;
}

vec4 GetTangent(Vertex vert, vec3 normal)
{
    const float PI = 3.1415926535;
    float tanAngle = 2.0 * PI * normUint8 * float(vert.Tangent >> 8);

    vec3 tangent = RodriguezDecode(normal, tanAngle);

    float bitangentSign = 2.0 * float(vert.Tangent & 0xFF) - 1.0;

    return vec4(tangent, bitangentSign);
}
