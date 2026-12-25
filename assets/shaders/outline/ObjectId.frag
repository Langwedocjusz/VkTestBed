#version 450

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_nonuniform_qualifier : require

#include "../inputs/AlphaMode.glsl"

layout(location = 0) in VertexData {
    vec2 TexCoord;
} vInData;

layout(location = 0) out uvec4 vOutColor;

#define MATERIAL_SET_IDX 1
#include "../inputs/Material.glsl"

layout(push_constant) uniform PushConstants {
    mat4 MVP;
    uint VertBuff[2];
    uint ObjectId;
    int  MaterialIdx;
} uPushConstants;

void main()
{
    //Sample albedo:
    #if defined(MATERIAL_BINDLESS)
    // TODO: Bad name, temporarily to make code below work the same.
    MaterialInfo uMaterial = Materials[uPushConstants.MaterialIdx];

    vec4 albedo = textureBindless(uMaterial.IdxAlbedo, vInData.TexCoord);
    #elif defined(MATERIAL_BINDFUL)
    vec4 albedo = texture(sAlbedoMap, vInData.TexCoord);
    #endif

    // Handle 'mask' mode by discarding fragments
    // below the alpha cutoff:
    if (uMaterial.AlphaMode == ALPHA_MODE_MASK)
    {
        if (albedo.a < uMaterial.AlphaCutoff)
            discard;
    }

    vOutColor = uvec4(
        (uPushConstants.ObjectId >> 0)  & 255,
        (uPushConstants.ObjectId >> 8)  & 255,
        (uPushConstants.ObjectId >> 16) & 255,
        (uPushConstants.ObjectId >> 24) & 255
    );
}