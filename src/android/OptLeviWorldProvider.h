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
// CPU triangle submission for the non-terrain material families identified
// in Gold Mine V2. All fields are copied synchronously; provider verifies
// the native material, draw phase, source attributes and Java semantic IDs.
// Attribute bits match locations 0..8 of the Java geometry ABI.
enum OptLeviSurfaceAttributeV1 {
    OPTLEVI_SURFACE_POSITION=1u<<0, OPTLEVI_SURFACE_COLOR=1u<<1,
    OPTLEVI_SURFACE_NORMAL=1u<<2, OPTLEVI_SURFACE_UV=1u<<3,
    OPTLEVI_SURFACE_LIGHT=1u<<4, OPTLEVI_SURFACE_ENTITY=1u<<5,
    OPTLEVI_SURFACE_MID_UV=1u<<6, OPTLEVI_SURFACE_TANGENT=1u<<7,
    OPTLEVI_SURFACE_MID_BLOCK=1u<<8
};
typedef struct OptLeviSurfaceVertexV1 {
    float position[3],color[4],normal[3],uv[2];
    uint32_t block_light,sky_light,bone_index;
    float entity[4],mid_uv[4],tangent[4],mid_block[3];
} OptLeviSurfaceVertexV1;
typedef struct OptLeviSurfaceDrawV1 {
    uint32_t struct_size,attributes,packed_uv,use_frame_camera;
    const char* java_program;
    const OptLeviSurfaceVertexV1* vertices;
    uint32_t vertex_count;
    const uint32_t* indices;
    uint32_t index_count;
    // Column-major affine native model transform into camera-relative space.
    // Actor material: model * Bones[bone_index]. Rigid materials: bone_count=0.
    float model[16];
    const float* bones; // bone_count*16 floats
    uint32_t bone_count;
    uint32_t native_program;
    const OptLeviSamplerV1* samplers;
    uint32_t sampler_count;
    const OptLeviUniformV1* uniforms;
    uint32_t uniform_count;
} OptLeviSurfaceDrawV1;
// Separate extension entry preserves the original v1 function table layout.
// Hand passes with a different projection must set use_frame_camera=0 and
// supply their verified legacy matrices. Shadow passes use light matrices.
#if defined(__GNUC__)
__attribute__((visibility("default")))
#endif
int optlevi_submit_surface_v1(uint64_t token,uint32_t phase,const OptLeviSurfaceDrawV1* draw);

// Bound surface extension: provider verifies program/phase and native
// transform/UV semantics. Capture reads the currently bound VAO/EBO, not
// caller-supplied position, color, normal or texture coordinate arrays.
// Semantic vertices supply ONLY light/entity/mid-UV/tangent/mid-block,
// in instance-major order over the full effective vertex span (including
// gaps). Pass no semantic array if none of those attributes are requested.
enum OptLeviBoundTransformV1 {
    OPTLEVI_BOUND_MODEL=0, OPTLEVI_BOUND_BONES=1, OPTLEVI_BOUND_INSTANCE_COLUMNS=2,
    OPTLEVI_BOUND_INSTANCE_ROWS=3, OPTLEVI_BOUND_INSTANCE_ROWS_BONES=4
};
typedef struct OptLeviBoundSurfaceV1 {
    uint32_t struct_size,native_program,index_type,attributes;
    int32_t count,first,instances,base_vertex;
    uint64_t index_offset;
    uint32_t transform,packed_uv,use_frame_camera;
    const char* java_program;
    const OptLeviSurfaceVertexV1* semantic_vertices;
    uint32_t semantic_count;
    // Affine transform of decoded UV (scale.xy, offset.xy). Identity is
    // {1,1,0,0}; provider supplies native UVAnimation semantics if applicable.
    float uv_scale_offset[4];
    const OptLeviSamplerV1* samplers;
    uint32_t sampler_count;
    const OptLeviUniformV1* uniforms;
    uint32_t uniform_count;
} OptLeviBoundSurfaceV1;
#if defined(__GNUC__)
__attribute__((visibility("default")))
#endif
int optlevi_submit_bound_surface_v1(uint64_t token,uint32_t phase,const OptLeviBoundSurfaceV1* draw);

// Cross-thread command manifest ABI. The native producer must carry the
// ticket and command_id through its real command packet to the GLES consumer.
// The ticket is generated by OptLevi; native pointer reuse is not identity.
// sequence is the verified order within a Java phase, not callback time.
// Every phase, including empty ones, has an explicit expected command count.
// Producer calls are CPU-only. Render calls use the selected EGL thread.
// Borrowed GPU resource contents must remain immutable until finish.
enum OptLeviAsyncCommandKindV1 {
    OPTLEVI_ASYNC_PACKED=0, OPTLEVI_ASYNC_MAPPED=1,
    OPTLEVI_ASYNC_SURFACE=2, OPTLEVI_ASYNC_BOUND_SURFACE=3, OPTLEVI_ASYNC_BOUND_PACKED=4
};
typedef struct OptLeviAsyncCommandV1 {
    uint32_t struct_size,phase,kind,sequence;
    uint64_t command_id,material_revision;
    const char* java_program;
    // A bound surface carries its material/lighting/UV contract from the
    // producer. Native GL program, index/vertex draw fields are supplied at
    // consumption, never read from the producer thread.
    const OptLeviBoundSurfaceV1* bound_surface;
    // Optional immutable block-state and per-face terrain contract for a
    // native indexed draw. The renderer supplies actual GL program, index
    // format, count, base vertex and offset when executing this command.
    const OptLeviPackedDrawV1* bound_packed;
} OptLeviAsyncCommandV1;
typedef struct OptLeviAsyncDrawV1 {
    uint32_t struct_size,native_program,index_type;
    int32_t count,first,instances,base_vertex;
    uint64_t index_offset;
} OptLeviAsyncDrawV1;
#if defined(__GNUC__)
#define OPTLEVI_ASYNC_EXPORT __attribute__((visibility("default")))
#else
#define OPTLEVI_ASYNC_EXPORT
#endif
OPTLEVI_ASYNC_EXPORT int optlevi_async_begin_v1(const uint32_t expected[5],uint64_t* ticket);
OPTLEVI_ASYNC_EXPORT int optlevi_async_record_v1(uint64_t ticket,const OptLeviAsyncCommandV1* command);
// Optional immutable world inputs, copied on the producer thread before
// closing its manifest. No GL calls or producer-owned pointers survive.
// Uniforms carry verified time, weather, player/light and other pack inputs;
// the camera fields are authoritative for the camera-related uniform family.
typedef struct OptLeviAsyncFrameInputsV1 {
    uint32_t struct_size,uniform_count;
    double eye[3];
    float view[16],projection[16];
    const char* native_biome;
    const OptLeviUniformV1* uniforms;
} OptLeviAsyncFrameInputsV1;
OPTLEVI_ASYNC_EXPORT int optlevi_async_set_frame_inputs_v1(uint64_t ticket,const OptLeviAsyncFrameInputsV1* inputs);
OPTLEVI_ASYNC_EXPORT int optlevi_async_close_v1(uint64_t ticket);
OPTLEVI_ASYNC_EXPORT int optlevi_async_cancel_v1(uint64_t ticket);
OPTLEVI_ASYNC_EXPORT int optlevi_async_attach_v1(uint64_t ticket,int32_t width,int32_t height,const float fog[4],uint64_t* token);
OPTLEVI_ASYNC_EXPORT int optlevi_async_submit_bound_v1(uint64_t token,uint64_t command_id,uint64_t material_revision,const OptLeviAsyncDrawV1* draw);
OPTLEVI_ASYNC_EXPORT int optlevi_async_submit_packed_v1(uint64_t token,uint64_t command_id,uint64_t material_revision,const OptLeviPackedDrawV1* draw);
OPTLEVI_ASYNC_EXPORT int optlevi_async_submit_mapped_v1(uint64_t token,uint64_t command_id,uint64_t material_revision,const OptLeviMappedDrawV1* draw);
OPTLEVI_ASYNC_EXPORT int optlevi_async_submit_surface_v1(uint64_t token,uint64_t command_id,uint64_t material_revision,const OptLeviSurfaceDrawV1* draw);
// Native executor arms precisely one upcoming triangle draw after binding
// its program/VAO. Expected fields come from that command, and OptLevi's
// intercepted GLES draw must agree before consuming the manifest entry.
// The arm is on the render thread only. Cancel aborts an incomplete frame.
OPTLEVI_ASYNC_EXPORT int optlevi_async_arm_draw_v1(uint64_t token,uint64_t command_id,uint64_t material_revision,const OptLeviAsyncDrawV1* expected);
OPTLEVI_ASYNC_EXPORT int optlevi_async_cancel_draw_v1(uint64_t token);
OPTLEVI_ASYNC_EXPORT int optlevi_async_finish_v1(uint64_t token,uint32_t verified_pre_hud_fbo);
#undef OPTLEVI_ASYNC_EXPORT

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
