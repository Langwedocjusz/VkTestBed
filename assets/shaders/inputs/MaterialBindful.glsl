#ifndef MATERIAL_SET_IDX
#define MATERIAL_SET_IDX 0
#endif

#extension GL_EXT_scalar_block_layout : require

layout(set = MATERIAL_SET_IDX, binding = 0) uniform sampler2D sAlbedoMap;
layout(set = MATERIAL_SET_IDX, binding = 1) uniform sampler2D sRougnessMap;
layout(set = MATERIAL_SET_IDX, binding = 2) uniform sampler2D sNormalMap;

layout(scalar, set = MATERIAL_SET_IDX, binding = 3) uniform MaterialBlock {
    int   DoubleSided;
    int   AlphaMode;
    float AlphaCutoff;
    vec3  TranslucentColor;
} uMaterial;