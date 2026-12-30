#extension GL_EXT_buffer_reference : require

// In this case the functions are totaly trivial and superfluous,
// but I want to have a consistent API between this and the
// compressed variant:

struct Vertex {
	vec3 Position;
	float TexCoordX;
	vec3 Normal;
	float TexCoordY;
	vec4 Tangent;
}; 

struct VertexHeader{
    // NOTE: GLSL Doesn't allow 
    int DummyVariable;
};

layout(buffer_reference, std430) readonly buffer VertexBuffer{ 
	Vertex Vertices[];
};

Vertex GetVertex(VertexBuffer buf, int vertexId)
{
    return buf.Vertices[vertexId];
}

VertexHeader GetVertexHeader(VertexBuffer buf)
{
    return VertexHeader(0);
}

vec3 GetPosition(Vertex vert, VertexHeader header)
{
    return vert.Position;
}

vec2 GetTexCoord(Vertex vert, VertexHeader header)
{
    return vec2(vert.TexCoordX, vert.TexCoordY);
}

vec3 GetNormal(Vertex vert)
{
    return vert.Normal;
}

vec4 GetTangent(Vertex vert, vec3 normal)
{
    return vert.Tangent;
}