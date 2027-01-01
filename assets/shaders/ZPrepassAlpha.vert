#version 460

#extension GL_EXT_scalar_block_layout : require
#extension GL_GOOGLE_include_directive : require

#define VERTEX_COMPRESSED
#include "inputs/Geometry.glsl"

layout(location = 0) out VertexData {
    vec2     TexCoord;
    flat int MaterialIdx;
} vOutData;

layout(scalar, set = 0, binding = 0) uniform CameraBlock {
    mat4 ViewProjection;
    vec3 Pos;
    vec3 Front;
} uCamera;

//layout(push_constant) uniform PushConstants {
//    mat4         Model;
//    VertexBuffer VertBuff;
//    int          AlphaToCoverageEnabled;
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
    DrawBuffer DrawBuf;
    int        AlphaToCoverageEnabled;
    int        Padding;
} uPushConstants;

void main() {
    //VertexHeader head = GetVertexHeader(uPushConstants.VertBuff);
    //Vertex       vert = GetVertex(uPushConstants.VertBuff, gl_VertexIndex);
    DrawData drawData = uPushConstants.DrawBuf.Data[gl_DrawID];

    VertexHeader head = GetVertexHeader(drawData.VertBuff);
    Vertex       vert = GetVertex(drawData.VertBuff, gl_VertexIndex);
    
    vec3 position = GetPosition(vert, head);
    vec2 texcoord = GetTexCoord(vert, head);

    //mat4 model = uPushConstants.Model;
    mat4 model = drawData.Transform;

    mat4 MVP = uCamera.ViewProjection * model;

    vOutData.TexCoord    = texcoord;
    vOutData.MaterialIdx = drawData.MaterialIdx;

    gl_Position = MVP * vec4(position, 1.0);
}