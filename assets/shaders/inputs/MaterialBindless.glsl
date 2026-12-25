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

layout(std430, set = MATERIAL_SET_IDX, binding = 0) readonly buffer MaterialBuffer {
   MaterialInfo Materials[];
};

layout(set = MATERIAL_SET_IDX, binding = 1) uniform sampler2D sTextures[];


vec4 textureBindless(int textureIdx, vec2 uv)
{
    return texture(sTextures[nonuniformEXT(textureIdx)], uv);
}