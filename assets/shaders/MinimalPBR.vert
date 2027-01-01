#version 460

#extension GL_EXT_scalar_block_layout : require
#extension GL_GOOGLE_include_directive : require

#define VERTEX_COMPRESSED
#include "inputs/Geometry.glsl"

layout(location = 0) out VertexData {
    vec2     TexCoord;
    vec3     Normal;
    vec4     Tangent;
    vec3     FragPos;
    flat int MaterialIdx;
} vOutData;

layout(scalar, set = 0, binding = 0) uniform CameraBlock {
    mat4  ViewProjection;
    vec3  Pos;
    vec3  Front;
} uCamera;

//layout(push_constant) uniform PushConstants {
//    mat4         Model;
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
    DrawBuffer DrawBuf;
} uPushConstants;

// Using adjugate transform matrix to transform normal vectors:
// Credit to Inigo Quilez: https://www.shadertoy.com/view/3s33zj
mat3 Adjugate(mat4 m)
{
    return mat3(cross(m[1].xyz, m[2].xyz), 
                cross(m[2].xyz, m[0].xyz), 
                cross(m[0].xyz, m[1].xyz));
}

void main() {
    DrawData drawData = uPushConstants.DrawBuf.Data[gl_DrawID];

    //mat4 model = uPushConstants.Model;
    mat4 model = drawData.Transform;
    mat4 MVP = uCamera.ViewProjection * model;
    
    //VertexHeader head = GetVertexHeader(uPushConstants.VertBuff);
    //Vertex       vert = GetVertex(uPushConstants.VertBuff, gl_VertexIndex);
    VertexHeader head = GetVertexHeader(drawData.VertBuff);
    Vertex       vert = GetVertex(drawData.VertBuff, gl_VertexIndex);
    
    vec3 position = GetPosition(vert, head);
    vec2 texcoord = GetTexCoord(vert, head);
    vec3 normal   = GetNormal(vert);
    vec4 tangent  = GetTangent(vert, normal);

    normal = normalize(Adjugate(model) * normal);
    
    vec3 tangent3 = vec3(model * vec4(tangent.xyz, 0.0));
    tangent3 = normalize(tangent3);

    vOutData.TexCoord    = texcoord;
    vOutData.Normal      = normal;
    vOutData.Tangent     = vec4(tangent3, tangent.w);
    vOutData.FragPos     = vec3(model * vec4(position, 1.0));
    vOutData.MaterialIdx = drawData.MaterialIdx;

    gl_Position = MVP * vec4(position, 1.0);
}