#version 450

#extension GL_GOOGLE_include_directive : require

//#include "../common/VertexNaive.glsl"
#include "../common/VertexCompressed.glsl"

layout(location = 0) out VertexData {
    vec2 TexCoord;
} vOut;

layout(push_constant) uniform constants {
    mat4         LightMVP;
    VertexBuffer VertBuff;
    vec2         TexCenter;
    vec2         TexExtent;
    int          MaterialIdx;
} uPushConstants;

void main() {
    Vertex vert = uPushConstants.VertBuff.Vertices[gl_VertexIndex];
    
    vec3 position = GetPosition(vert);
    vec2 texcoord = GetTexCoord(vert);

    texcoord *= uPushConstants.TexExtent;
    texcoord += uPushConstants.TexCenter;

    vOut.TexCoord = texcoord;
    
    gl_Position = uPushConstants.LightMVP * vec4(position, 1.0);
}