#version 450

#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_demote_to_helper_invocation : require
#extension GL_EXT_nonuniform_qualifier : require

layout(location = 0) in vec2 vTexCoord;

// NOTE: With Alpha to Coverage disabled this has nowhere to write.
// This doesn't cause harm on its own, but can trigger validation layers
// when debugging.
// TODO: #ifdef + changing shader permutation on setting change? 
layout(location = 0) out vec4 vOutAlpha;

// Bindfull path:
//layout(set = 1, binding = 0) uniform sampler2D sAlbedoMap;
//
//layout(scalar, set = 1, binding = 3) uniform MaterialBlock {
//    int   DoubleSided;
//    int   AlphaMode;
//    float AlphaCutoff;
//    vec3  TranslucentColor;
//} uMaterial;

// Bindless path:
struct MaterialInfo{
    int   IdxAlbedo;
    int   IdxRoughness;
    int   IdxNormal;
    int   DoubleSided;
    float AlphaCutoff;
    int   AlphaMode;
    uint  Pad[2];
    vec4  TranslucentColor;
};

layout(std430, set = 1, binding = 0) readonly buffer MaterialBuffer {
   MaterialInfo Materials[];
};

layout(set = 1, binding = 1) uniform sampler2D sTextures[];

layout(push_constant) uniform PushConstants {
    mat4 Transform;
    uint VertBuff[2];
    int  AlphaToCoverageEnabled;
    int  MaterialIdx;
} uPushConstants;

void main()
{
    // TODO: Bad name, temporarily to make code below work the same.
    MaterialInfo uMaterial = Materials[uPushConstants.MaterialIdx];

    // Sample albedo:
    //vec4 albedo = texture(sAlbedoMap, vTexCoord);
    vec4 albedo = texture(sTextures[nonuniformEXT(uMaterial.IdxAlbedo)], vTexCoord);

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