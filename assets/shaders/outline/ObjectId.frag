#version 450

#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_nonuniform_qualifier : require

layout(location = 0) in VertexData {
    vec2 TexCoord;
} vInData;

layout(location = 0) out uvec4 vOutColor;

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
    mat4 MVP;
    uint DeviceAddress[2];
    vec2 TexCenter;
    vec2 TexExtent;
    uint ObjectId;
    int  MaterialIdx;
} uPushConstants;

// Matches enum definitions from cpp:
#define ALPHA_MODE_MASK 1
#define ALPHA_MODE_BLEND 2

void main()
{
    // TODO: Bad name, temporarily to make code below work the same.
    MaterialInfo uMaterial = Materials[uPushConstants.MaterialIdx];

    //Sample albedo:
    //vec4 albedo = texture(sAlbedoMap, vInData.TexCoord);
    vec4 albedo = texture(sTextures[nonuniformEXT(uMaterial.IdxAlbedo)], vInData.TexCoord);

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