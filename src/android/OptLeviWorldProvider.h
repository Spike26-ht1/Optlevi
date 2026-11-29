#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// OptLevi native provider ABI v1. All pointers are borrowed for the call;
// strings are NUL-terminated. Call exclusively on the game's GLES thread.
// All coordinate/phase/material semantics MUST be verified by the provider.
// Returns 1 on success, 0 on rejection; error text is thread-local.
enum OptLeviWorldPhaseV1 {
    OPTLEVI_SHADOW_OPAQUE=0, OPTLEVI_SHADOW_TRANSLUCENT=1,
    OPTLEVI_OPAQUE=2, OPTLEVI_HAND=3, OPTLEVI_TRANSLUCENT=4
};
typedef struct OptLeviPropertyV1 { const char* name; const char* value; } OptLeviPropertyV1;
typedef struct OptLeviFaceV1 {
    const char* block;
    const OptLeviPropertyV1* properties;
    uint32_t property_count;
    float center[3];
} OptLeviFaceV1;
typedef struct OptLeviSamplerV1 {const char* native_name;const char* java_name;} OptLeviSamplerV1;
typedef struct OptLeviUniformV1 {
    const char* name;
    uint32_t gl_type;
    float floats[16];
    int32_t ints[4];
} OptLeviUniformV1;
typedef struct OptLeviPackedDrawV1 {
    uint32_t struct_size;
    uint32_t native_program, index_type;
    int32_t index_count, base_vertex;
    uint64_t index_offset, batch_key, revision;
    uint32_t position, color, uv, light, light_component;
    float scale[3], translation[3];
    const char* java_program;
    const OptLeviFaceV1* faces;
    uint32_t face_count;
    const OptLeviSamplerV1* samplers;
    uint32_t sampler_count;
    const OptLeviUniformV1* uniforms;
    uint32_t uniform_count;
    // Main camera matrices are taken from publish_camera. Shadow stages
    // use light matrices. Absolute origin and offset cannot both be set.
    uint32_t has_chunk_origin;
    double chunk_origin[3];
    float terrain_offset[3];
} OptLeviPackedDrawV1;
// Already mapped Java attribute ABI, locations 0..8. The provider owns
// VAO/VBO/EBO and texture lifetime until finish_frame. Not a native VAO
// reinterpretation. GL_TRIANGLES only.
typedef struct OptLeviMappedDrawV1 {
    uint32_t struct_size, vao, index_type;
    int32_t first, count, instances;
    uint64_t index_offset;
    const char* java_program;
    const OptLeviSamplerV1* samplers;
    uint32_t sampler_count, native_program;
    const OptLeviUniformV1* uniforms;
    uint32_t uniform_count;
    float terrain_offset[3];
} OptLeviMappedDrawV1;
typedef struct OptLeviWorldApiV1 {
    uint32_t abi_version, struct_size;
    int (*begin_frame)(int32_t width,int32_t height,const float fog[4],uint64_t* token);
    int (*publish_camera)(const double eye[3],const float view[16],const float projection[16]);
    int (*publish_uniforms)(const OptLeviUniformV1* values,uint32_t count);
    int (*submit_packed)(uint64_t token,uint32_t phase,const OptLeviPackedDrawV1* draw);
    int (*submit_mapped)(uint64_t token,uint32_t phase,const OptLeviMappedDrawV1* draw);
    int (*seal_phase)(uint64_t token,uint32_t phase);
    int (*finish_frame)(uint64_t token,uint32_t verified_pre_hud_fbo);
    int (*abort_frame)(uint64_t token);
    int (*release_batch)(uint64_t batch_key,uint64_t revision);
    const char* (*last_error)(void);
} OptLeviWorldApiV1;
// The table is immutable and valid until the OptLevi module is unloaded.
#if defined(__GNUC__)
__attribute__((visibility("default")))
#endif
const OptLeviWorldApiV1* optlevi_get_world_api_v1(void);
// A versioned observation-only draw event. This is not a renderer phase,
// and it contains no block identity or valid scene attachment guarantee.
typedef struct OptLeviNativeDrawV1 {
    uint32_t struct_size,program,framebuffer,mode,index_type;
    int32_t count,instances,first,base_vertex;
    uint64_t index_offset;
    uint32_t indexed;
} OptLeviNativeDrawV1;
typedef void (*OptLeviNativeDrawCallbackV1)(const OptLeviNativeDrawV1* draw,void* user);
// Register/unregister only on the render thread. Callback runs before
// forwarded vanilla draw, must not throw, and must not retain the pointer.
// Unregister and quiesce the game render thread before unloading code.
#if defined(__GNUC__)
__attribute__((visibility("default")))
#endif
int optlevi_set_native_draw_callback_v1(OptLeviNativeDrawCallbackV1 cb,void* user);
#ifdef __cplusplus
}
#endif
