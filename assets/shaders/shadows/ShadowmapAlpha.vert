#version 460

#extension GL_GOOGLE_include_directive : require

#define VERTEX_COMPRESSED
#include "../inputs/Geometry.glsl"

layout(location = 0) out VertexData {
    vec2     TexCoord;
    flat int MaterialIdx;
} vOut;

//layout(push_constant) uniform constants {
//    mat4         LightMVP;
//    VertexBuffer VertBuff;
//    int          MaterialIdx;
//} uPushConstants;

struct DrawData{
    mat4         Transform;
    VertexBuffer VertBuff;
    int          MaterialIdx;
    uint         DrawCommand[5];
};

layout(buffer_reference, std430) readonly buffer DrawBuffer{
    DrawData Data[];
};

layout(push_constant) uniform PushConstants{
    mat4       LightVP;
    DrawBuffer DrawBuf;
    uint       Padding[2];
} uPushConstants;

void main() {
    //VertexHeader head = GetVertexHeader(uPushConstants.VertBuff);
    //Vertex       vert = GetVertex(uPushConstants.VertBuff, gl_VertexIndex);
    DrawData drawData = uPushConstants.DrawBuf.Data[gl_DrawID];

    VertexHeader head = GetVertexHeader(drawData.VertBuff);
    Vertex       vert = GetVertex(drawData.VertBuff, gl_VertexIndex);
    
    vec3 position = GetPosition(vert, head);
    vec2 texcoord = GetTexCoord(vert, head);

    vOut.TexCoord    = texcoord;
    vOut.MaterialIdx = drawData.MaterialIdx;
    
    // TODO: This used to get precomputed MVP, cull shader
    // should be changed to write that as well.
    //gl_Position = uPushConstants.LightMVP * vec4(position, 1.0);
    mat4 MVP = uPushConstants.LightVP * drawData.Transform;
    gl_Position = MVP * vec4(position, 1.0);
}