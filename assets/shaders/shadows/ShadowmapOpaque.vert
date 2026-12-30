#version 450

#extension GL_GOOGLE_include_directive : require

#define VERTEX_COMPRESSED
#include "../inputs/Geometry.glsl"

layout(push_constant) uniform PushConstants {
    mat4         LightMVP;
    VertexBuffer VertBuff;
    int          MaterialIdx;
} uPushConstants;

void main() {
    VertexHeader head = GetVertexHeader(uPushConstants.VertBuff);
    Vertex       vert = GetVertex(uPushConstants.VertBuff, gl_VertexIndex);
    
    vec3 position = GetPosition(vert, head);

    gl_Position = uPushConstants.LightMVP * vec4(position, 1.0);
}