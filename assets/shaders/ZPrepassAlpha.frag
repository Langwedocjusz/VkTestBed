#version 460

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_demote_to_helper_invocation : require
#extension GL_EXT_nonuniform_qualifier : require

layout(location = 0) in VertexData {
    vec2     TexCoord;
    flat int MaterialIdx;
} vInData;

// NOTE: With Alpha to Coverage disabled this has nowhere to write.
// This doesn't cause harm on its own, but can trigger validation layers
// when debugging.
// TODO: #ifdef + changing shader permutation on setting change? 
layout(location = 0) out vec4 vOutAlpha;

#define MATERIAL_SET_IDX 1
#include "inputs/Material.glsl"

//layout(push_constant) uniform PushConstants {
//    mat4 Transform;
//    uint VertBuff[2];
//    int  AlphaToCoverageEnabled;
//    int  MaterialIdx;
//} uPushConstants;

layout(push_constant) uniform PushConstants{
    uint DrawBuf[2];
    int  AlphaToCoverageEnabled;
    int  Padding;
} uPushConstants;

void main()
{
    // Sample albedo:
    #if defined(MATERIAL_BINDLESS)
    // TODO: Bad name, temporarily to make code below work the same.
    //MaterialInfo uMaterial = Materials[uPushConstants.MaterialIdx];
    MaterialInfo uMaterial = Materials[vInData.MaterialIdx];

    vec4 albedo = texture(sTextures[nonuniformEXT(uMaterial.IdxAlbedo)], vInData.TexCoord);
    #elif defined(MATERIAL_BINDFUL)
    vec4 albedo = texture(sAlbedoMap, vInData.TexCoord);
    #endif

    if (uPushConstants.AlphaToCoverageEnabled == 1)
    {
        float alpha = albedo.a;
        alpha = (alpha - uMaterial.AlphaCutoff) / max(fwidth(alpha), 0.0001) + 0.5;
        vOutAlpha.a = alpha;
    }
    else
    {
        if (albedo.a < uMaterial.AlphaCutoff)
            discard;
    }
}