#version 450

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_demote_to_helper_invocation : require
#extension GL_EXT_nonuniform_qualifier : require

#define USE_NORMAL_MAPPING
#define NORMAL_MAPPING_SHADOWS
#define SOFT_SHADOWS
#define TRANSLUCENCY

//#define SSAO_DEBUG_VIEW
//#define SHADOW_DEBUG_VIEW
//#define SHADOW_DEBUG_DEPTH
//#define NO_ALBEDO_DEBUG_VIEW

#include "common/Pbr.glsl"
#include "common/SphericalHarmonics.glsl"
#include "common/DebugGrid.glsl"
#include "shadows/ShadowClient.glsl"

layout(location = 0) in VertexData {
    vec2 TexCoord;
    vec3 Normal;
    vec4 Tangent;
    vec3 FragPos;
} vInData;

layout(location = 0) out vec4 vOutColor;

layout(scalar, set = 0, binding = 0) uniform CameraBlock {
    mat4 ViewProjection;
    vec3 Pos;
    vec3 Front;
} uCamera;

layout(scalar, set = 0, binding = 1) uniform DynamicBlock {
    mat4  LightViewProjection[SHADOW_NUM_CASCADES];
    float CascadeBounds[SHADOW_NUM_CASCADES];
    float CascadeTexelSizes[SHADOW_NUM_CASCADES];
    float DirectionalFactor;
    float EnvironmentFactor;
    float EnvironmentSaturation;
    float ShadowBiasLight;
    float ShadowBiasNormal;
    int   AOEnabled;
    int   NormalMappingShadowsEnabled;
    int   AlphaToCoverageEnabled;
    vec2  DrawExtent; 
} uDynamic;

layout(scalar, set = 1, binding = 0) uniform EnvBlock {
    int   DirLightOn;
    vec3  LightDir;
    vec3  LightColor;
    int   HdriEnabled;
    float MaxReflectionLod;
} uEnv;

layout(std140, set = 1, binding = 1) readonly buffer SHBuffer {
   SHData bIrradiance;
};

layout(set = 1, binding = 2) uniform samplerCube sPrefilteredMap;
layout(set = 1, binding = 3) uniform sampler2D sIntegrationMap;

layout(set = 2, binding = 0) uniform sampler2DArrayShadow sShadowMap;
layout(set = 2, binding = 1) uniform sampler2D sAOMap;

// Bindfull path:
//layout(set = 3, binding = 0) uniform sampler2D sAlbedoMap;
//layout(set = 3, binding = 1) uniform sampler2D sRougnessMap;
//layout(set = 3, binding = 2) uniform sampler2D sNormalMap;
//
//layout(scalar, set = 3, binding = 3) uniform MaterialBlock {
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

layout(std430, set = 3, binding = 0) readonly buffer MaterialBuffer {
   MaterialInfo Materials[];
};

layout(set = 3, binding = 1) uniform sampler2D sTextures[];

layout(push_constant) uniform PushConstants {
    mat4 Model;
    uint VertBuff[2];
    int  MaterialIdx;
} uPushConstants;

vec3 GetSkyLight(vec3 normal, vec3 view, vec3 diffuse, vec3 f0, float roughness)
{
    vec3 irradiance = SH_HemisphereConvolve(bIrradiance, normal);
    vec3 diffuseIBL = diffuse * irradiance;

    vec3 R = reflect(-view, normal);

    vec3 prefilteredColor = textureLod(sPrefilteredMap, R,  roughness * uEnv.MaxReflectionLod).rgb;

    vec3 F        = F_SchlickRoughness(max(dot(normal, view), 0.0), f0, roughness);
    vec2 envBRDF  = texture(sIntegrationMap, vec2(max(dot(normal, view), 0.0), roughness)).rg;
    vec3 specularIBL = prefilteredColor * (F * envBRDF.x + envBRDF.y);

    return uDynamic.EnvironmentFactor * (diffuseIBL + specularIBL);
}

float GeometricSpecularAA(float roughness, vec3 normal)
{
    // Geometric Specular Antialiasing. Source:
    // https://www.jp.square-enix.com/tech/library/pdf/ImprovedGeometricSpecularAA.pdf
    // Increasing shading roughness by a term proportional to local variance
    // of normal vector.

    const float SIGMA2 = 0.25;
    const float KAPPA  = 0.18;

    float roughness2 = roughness*roughness;

    vec3 dndu = dFdx(normal) , dndv = dFdy(normal);
    float variance = SIGMA2 * (dot( dndu , dndu ) + dot( dndv , dndv ));
    float kernelRoughness2 = min(2.0 * variance , KAPPA );
    float filteredRoughness2 = clamp(roughness2 + kernelRoughness2, 0.0, 1.0);

    // NOTE: In current implementation IBL uses alpha = perceptualRougness
    // while directional light PBR uses the value squared. 
    // For now we just do the square root here, if IBL could work with squared
    // roughness this would be obsolete:
    return sqrt(filteredRoughness2);
}

// TODO: Centralize this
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

    float alpha = 1.0;

    // Handle 'mask' mode by discarding fragments
    // below the alpha cutoff:

    if (uMaterial.AlphaMode == ALPHA_MODE_MASK)
    {
        if (uDynamic.AlphaToCoverageEnabled == 1)
        {
            // Rendered using Alpha to Covarage, method described in:
            // https://bgolus.medium.com/anti-aliased-alpha-test-the-esoteric-alpha-to-coverage-8b177335ae4f
            alpha = albedo.a;
            alpha = (alpha - uMaterial.AlphaCutoff) / max(fwidth(alpha), 0.0001) + 0.5;
        }
        else
        {   
            if (albedo.a < uMaterial.AlphaCutoff)
                discard;
        }
    }

    // For 'blend' mode get fragment's opacity
    // from albedo map:
    if (uMaterial.AlphaMode == ALPHA_MODE_BLEND)
    {
        alpha = albedo.a;
    }

    //Handle debug views:
    #ifdef NO_ALBEDO_DEBUG_VIEW
    albedo.rgb = vec3(1);
    #endif

    #ifdef SSAO_DEBUG_VIEW
    if (uDynamic.AOEnabled == 1)
    {
        vec2 aoUV = vec2(gl_FragCoord.xy) / uDynamic.DrawExtent;

        vec4 aoSample = texture(sAOMap, aoUV);

        float ao = aoSample.a;
        ao = pow(ao, 2.2);

        vOutColor = vec4(vec3(ao), 1.0);
        
        //Preview reconstructed normals:
        //vec3 norm = 2.0 * aoSample.rgb - 1.0;
        //vec3 norm = aoSample.rgb;
        //vOutColor = vec4(norm, 1.0);
        
        return;
    }
    #endif

    #ifdef SHADOW_DEBUG_VIEW
    {
        uint cascadeIdx = GetCascadeIdx(vInData.FragPos, uCamera.Pos, uCamera.Front, uDynamic.CascadeBounds);

        vec4 lightCoord = uDynamic.LightViewProjection[cascadeIdx] * vec4(vInData.FragPos, 1.0);
        vec3 projCoords = lightCoord.xyz / lightCoord.w;
        vec2 uv = (projCoords.xy * 0.5 + 0.5);
    
        float diff = 0.8 + 0.2 * dot(vInData.Normal, normalize(vec3(1,1,1)));

        const vec3 okColors[3] = vec3[3](vec3(1.0,0.5,0.5),vec3(0.5,1.0,0.5), vec3(0.5,0.5,1.0));

        vec3 color = diff * DebugGrid(uv, okColors[cascadeIdx]);

        #ifdef SHADOW_DEBUG_DEPTH
        vec3 less = vec3(1,0,0);
        vec3 more = vec3(0,0,1);
        
        color = vec3(diff);
        
        if (projCoords.z < 0.0) color *= less;
        if (projCoords.z > 1.0) color *= more;     
        #endif
    
        vOutColor = vec4(pow(color, vec3(2.2)), 1.0);
        return;
    }
    #endif

    //Sample roughness:
    //vec4 roughnesMetallic = texture(sRougnessMap, vInData.TexCoord);
    vec4 roughnesMetallic = texture(sTextures[nonuniformEXT(uMaterial.IdxRoughness)], vInData.TexCoord);

    float roughness = roughnesMetallic.g;
    float metallic = roughnesMetallic.b;

    //Do normal mapping or use vertex normal:
    vec3 N = vInData.Normal;

    //Handle two-sided geometry by flipping normals
    //facing away from view:
    if (!gl_FrontFacing)
    {
        N = -N;
    }

    #ifdef USE_NORMAL_MAPPING
    vec3 T = vInData.Tangent.xyz;
    vec3 B = vInData.Tangent.w * cross(N,T);

    mat3 TBN = mat3(T,B,N);

    //vec3 texNormal = texture(sNormalMap, vInData.TexCoord).xyz;
    vec3 texNormal = texture(sTextures[nonuniformEXT(uMaterial.IdxNormal)], vInData.TexCoord).xyz;
    texNormal = 2.0 * texNormal - 1.0;

    vec3 normal = normalize(TBN * texNormal);

    #else
    vec3 normal = N;
    #endif

    //Construct view vector:
    vec3 view = normalize(uCamera.Pos - vInData.FragPos);

    //Calculate specular reflectance f0:
    vec3 f0 = metallic * albedo.rgb;
    vec3 diffuse = (1.0 - metallic) * albedo.rgb;

    // Roughness correction for geometric specular AA:
    roughness = GeometricSpecularAA(roughness, normal);

    //Calculate lighting:
    vec3 litColor = vec3(0);

    litColor = GetSkyLight(normal, view, diffuse, f0, roughness);
    
    // Adjust sky lighting saturation:
    const vec3 lumaWeights = vec3(0.299, 0.587, 0.114);
    float gray = dot(litColor, lumaWeights);
    litColor = mix(vec3(gray), litColor, uDynamic.EnvironmentSaturation);

    // Apply ambient occlusion if enabled, and material is not transparent:
    if (uDynamic.AOEnabled == 1 && uMaterial.AlphaMode != ALPHA_MODE_BLEND)
    {
        vec2 aoUV = vec2(gl_FragCoord.xy) / uDynamic.DrawExtent;

        float ao = texture(sAOMap, aoUV).a;
        
        litColor *= ao;
    }

    #ifdef TRANSLUCENCY
    if(uMaterial.DoubleSided == 1)
    {
        vec3 irradiance = SH_HemisphereConvolve(bIrradiance, -normal);
        litColor += uDynamic.EnvironmentFactor * uMaterial.TranslucentColor.rgb * diffuse * irradiance;
    }
    #endif

    if(uEnv.DirLightOn != 0)
    {
        const vec3 lcol = uDynamic.DirectionalFactor * uEnv.LightColor;

        vec3 dirResponse = BRDF(normal, view, uEnv.LightDir, roughness, diffuse, f0);
        
        float shadow = 1.0;
        if (dirResponse != vec3(0) || (uMaterial.DoubleSided == 1))
        {
            vec3 fragPos = vInData.FragPos;

            uint cascadeIdx = GetCascadeIdx(fragPos, uCamera.Pos, uCamera.Front, uDynamic.CascadeBounds);

            float maxBiasL = uDynamic.ShadowBiasLight  * uDynamic.CascadeTexelSizes[0];
            float maxBiasN = uDynamic.ShadowBiasNormal * uDynamic.CascadeTexelSizes[0];

            ShadowBias bias = CalculateShadowBias(N, uEnv.LightDir, maxBiasL, maxBiasN);

            //Apply normal bias to shadowed position:
            fragPos += bias.Normal * N;

            mat4 lightProj = uDynamic.LightViewProjection[cascadeIdx];
            vec4 lightPos =  lightProj * vec4(fragPos, 1.0);

            #ifdef SOFT_SHADOWS
            shadow = FilterPCF(sShadowMap, lightPos, bias.Light, cascadeIdx);
            #else
            shadow = CalculateShadowFactor(sShadowMap, lightPos, vec2(0), bias.Light, cascadeIdx);
            #endif

            shadow = pow(shadow, 2.2);
        }

        float normalShadow = 1.0;
        
        if (uDynamic.NormalMappingShadowsEnabled == 1)
        {
            // Technique invented by Boris Vorontsov: 
            // http://enbdev.com/doc_normalmappingshadows.htm
            // This is independent implementation of the same idea.

            const int   NUM_STEPS      = 8;
            const float TEXEL_RAD      = 25.0;
            const float NORMAL_SCALING = 5.0;
            const float PENUMBRA_WIDTH = 0.6;

            vec2 uv0 = vInData.TexCoord;

            vec3 lDir3 = uEnv.LightDir;

            float sinAlpha = dot(lDir3, N);
            float cosAlpha = sqrt(1.0 - sinAlpha*sinAlpha);

            vec2 lDir2  = vec2(1.0, sinAlpha/cosAlpha);

            vec2 uvlDir = vec2(dot(lDir3, B), dot(lDir3, -T));

            if (length(uvlDir) > 0.005)
                uvlDir = normalize(uvlDir);

            //vec2  textureSize = vec2(textureSize(sNormalMap, 0));
            vec2  textureSize = vec2(textureSize(sTextures[nonuniformEXT(uMaterial.IdxNormal)], 0));
            float texelSize = 1.0 / max(textureSize.x, textureSize.y);

            float maxT = TEXEL_RAD * texelSize;

            float groundH = 0.0;

            float penumbra = 1.0;

            float oldT = 0.0;

            for (int i=1; i<=NUM_STEPS; i++)
            {
                float tfac = float(i) / float(NUM_STEPS);
                tfac = tfac * tfac;

                float t = tfac * maxT;
                float dt = t - oldT;
                oldT = t;

                vec2 uv = uv0 + t * uvlDir;

                //vec3 n = 2.0 * texture(sNormalMap, uv).xyz - 1.0;
                vec3 n = 2.0 * texture(sTextures[nonuniformEXT(uMaterial.IdxNormal)], uv).xyz - 1.0;
                n *= -1.0;

                float dH = dot(n.xy, uvlDir) * dt;
                groundH += NORMAL_SCALING * dH;

                float lightH = t * lDir2.y;

                float heightDiff  = max(0, groundH - lightH);
                float availHeight = PENUMBRA_WIDTH * t;
                float shadowedRatio = heightDiff / availHeight;
                float penumbraEstimate = 1.0 - clamp(shadowedRatio, 0.0, 1.0);
                penumbra = min(penumbra, penumbraEstimate);
            }

            normalShadow = penumbra;
        }

        litColor += (normalShadow * shadow) * lcol * dirResponse;

        #ifdef TRANSLUCENCY
        if(uMaterial.DoubleSided == 1)
        {
            vec3 translucent = DiffuseBRDF(-normal, uEnv.LightDir, diffuse);

            litColor += uMaterial.TranslucentColor.rgb * shadow * lcol * translucent;
        }
        #endif
    }

    vOutColor = vec4(litColor, alpha);
}