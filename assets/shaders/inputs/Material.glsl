// Default define, only useful to control what
// shader language server will display when editing
// code, since application will supply its definitions.
//#if !defined(MATERIAL_BINDLESS) && !defined(MATERIAL_BINDLESS) 
//#define MATERIAL_BINDLESS
//#endif

#ifdef MATERIAL_BINDFUL
#include "./MaterialBindful.glsl"
#endif

#ifdef MATERIAL_BINDLESS
#include "./MaterialBindless.glsl"
#endif