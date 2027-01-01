#version 460

#extension GL_EXT_scalar_block_layout : require
#extension GL_GOOGLE_include_directive : require

#define VERTEX_COMPRESSED
#include "../inputs/Geometry.glsl"

layout(location = 0) out VertexData {
    vec2 TexCoord;
} vOut;

layout(scalar, set = 0, binding = 0) uniform CameraBlock {
    mat4 ViewProjection;
    vec3 Pos;
    vec3 Front;
} uCamera;

layout(push_constant) uniform PushConstants {
    mat4         Model;
    VertexBuffer VertBuff;
    int          MaterialIdx;
} uPushConstants;

void main() {
    VertexHeader head = GetVertexHeader(uPushConstants.VertBuff);
    Vertex       vert = GetVertex(uPushConstants.VertBuff, gl_VertexIndex);
    
    vec3 position = GetPosition(vert, head);
    vec2 texcoord = GetTexCoord(vert, head);

    mat4 MVP = uCamera.ViewProjection * uPushConstants.Model;

    vOut.TexCoord = texcoord;

    gl_Position = MVP * vec4(position, 1.0);
}