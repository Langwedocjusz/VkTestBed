#version 450

#extension GL_GOOGLE_include_directive : require

#define VERTEX_COMPRESSED
#include "../inputs/Geometry.glsl"

layout(location = 0) out VertexData {
    vec2 TexCoord;
} vOut;

layout(push_constant) uniform constants {
    mat4         LightMVP;
    VertexBuffer VertBuff;
    int          MaterialIdx;
} uPushConstants;

void main() {
    VertexHeader head = GetVertexHeader(uPushConstants.VertBuff);
    Vertex       vert = GetVertex(uPushConstants.VertBuff, gl_VertexIndex);
    
    vec3 position = GetPosition(vert, head);
    vec2 texcoord = GetTexCoord(vert, head);

    vOut.TexCoord = texcoord;
    
    gl_Position = uPushConstants.LightMVP * vec4(position, 1.0);
}