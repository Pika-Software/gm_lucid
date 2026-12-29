/*

The parts of vkd3d-shader that nothing here uses. HLSL becomes Direct3D 9 bytecode: without SPIR-V, GLSL, Metal and DXIL the
module is much smaller.

LGPL-2.1-or-later like vkd3d, see LICENSE.

*/

#include "config.h"
#include "vkd3d_shader_private.h"

int dxil_parse(const struct vkd3d_shader_compile_info *compile_info, uint64_t config_flags,
        struct vkd3d_shader_message_context *message_context, struct vsir_program *program)
{
    return VKD3D_ERROR_NOT_IMPLEMENTED;
}

int glsl_compile(struct vsir_program *program, uint64_t config_flags,
        const struct vkd3d_shader_scan_combined_resource_sampler_info *combined_sampler_info,
        const struct vkd3d_shader_compile_info *compile_info, struct vkd3d_shader_code *out,
        struct vkd3d_shader_message_context *message_context)
{
    return VKD3D_ERROR_NOT_IMPLEMENTED;
}

int spirv_compile(struct vsir_program *program, uint64_t config_flags,
        const struct vkd3d_shader_compile_info *compile_info, struct vkd3d_shader_code *out,
        struct vkd3d_shader_message_context *message_context)
{
    return VKD3D_ERROR_NOT_IMPLEMENTED;
}

int msl_compile(struct vsir_program *program, uint64_t config_flags,
        const struct vkd3d_shader_compile_info *compile_info, struct vkd3d_shader_code *out,
        struct vkd3d_shader_message_context *message_context)
{
    return VKD3D_ERROR_NOT_IMPLEMENTED;
}
