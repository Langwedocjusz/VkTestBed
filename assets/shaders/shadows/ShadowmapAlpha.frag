#version 450

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_demote_to_helper_invocation : require
#extension GL_EXT_nonuniform_qualifier : require

layout(location = 0) in VertexData {
    vec2 TexCoord;
} vInData;

#define MATERIAL_BINDLESS
#define MATERIAL_SET_IDX 0
#include "../inputs/Material.glsl"

layout(push_constant) uniform constants {
    mat4 MVP;
    uint VertBuff[2];
    int  MaterialIdx;
} uPushConstants;

void main()
{
    // TODO: Bad name, temporarily to make code below work the same.
    MaterialInfo uMaterial = Materials[uPushConstants.MaterialIdx];

    //Sample albedo:
    //vec4 albedo = texture(sAlbedoMap, vInData.TexCoord);
    vec4 albedo = texture(sTextures[nonuniformEXT(uMaterial.IdxAlbedo)], vInData.TexCoord);

    //Discard fragment if transparent:
    if (albedo.a < uMaterial.AlphaCutoff)
        discard;
}