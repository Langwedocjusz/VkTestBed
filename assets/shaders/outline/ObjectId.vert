#version 460

#extension GL_EXT_scalar_block_layout : require
#extension GL_GOOGLE_include_directive : require

#define VERTEX_COMPRESSED
#include "../inputs/Geometry.glsl"

layout(location = 0) out VertexData {
    vec2 TexCoord;
} OutData;

layout(push_constant) uniform PushConstants {
    mat4         MVP;
    VertexBuffer VertBuff;
    uint         ObjectId;
    int          MaterialIdx;
} uPushConstants;

void main() {
    VertexHeader head = GetVertexHeader(uPushConstants.VertBuff);
    Vertex       vert = GetVertex(uPushConstants.VertBuff, gl_VertexIndex);
    
    vec3 position = GetPosition(vert, head);
    vec2 texcoord = GetTexCoord(vert, head);

    OutData.TexCoord = texcoord;
    
    gl_Position = uPushConstants.MVP * vec4(position, 1.0);
}