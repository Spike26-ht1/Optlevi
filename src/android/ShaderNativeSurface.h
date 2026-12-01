#pragma once
#include "OptLeviWorldProvider.h"
#include "ShaderMeshMapping.h"
#include "ShaderCameraMath.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
namespace modmenu::android::shaderworld::surface {
namespace camera=shaderbridge::camera;
inline bool affine(camera::Matrix const& m){
    return std::all_of(m.begin(),m.end(),[](float x){return std::isfinite(x);})&&
        std::abs(m[3])<1e-5f&&std::abs(m[7])<1e-5f&&std::abs(m[11])<1e-5f&&
        std::abs(m[15]-1.0f)<1e-5f;
}
inline mesh::V3 transform(camera::Matrix const& m,const float* v,float w){
    mesh::V3 out{};
    for(unsigned row=0;row<3;++row)
        out[row]=m[row]*v[0]+m[4+row]*v[1]+m[8+row]*v[2]+m[12+row]*w;
    return out;
}
inline bool finite(const float* values,unsigned count){
    for(unsigned i=0;i<count;++i)if(!std::isfinite(values[i]))return false;
    return true;
}
// The source contract is the compiled Actor / ItemInHand / rigid material
// transform, not a terrain quad. No unavailable light, entity ID, normal,
// tangent or material attribute is silently bound to zero.
inline bool map(OptLeviSurfaceDrawV1 const& source,unsigned required,
                std::vector<mesh::JavaVertex>& vertices,
                std::vector<std::uint32_t>& indices,std::string& error){
    auto fail=[&](char const* msg){error=msg;return false;};
    constexpr unsigned all=0x1ffu;
    if(source.struct_size!=sizeof(OptLeviSurfaceDrawV1)||
       !(source.attributes&OPTLEVI_SURFACE_POSITION)||(source.attributes&~all)||
       (required&~source.attributes)||source.packed_uv>1||source.use_frame_camera>1||
       !source.vertices||source.vertex_count<3||source.vertex_count>65536||
       !source.indices||source.index_count<3||source.index_count%3||source.index_count>196608||
       source.bone_count>8||(source.bone_count&&!source.bones))
        return fail("Invalid or incomplete native surface inputs");
    camera::Matrix model{};
    std::copy_n(source.model,16,model.begin());
    if(!affine(model))return fail("Invalid native surface model transform");
    std::array<camera::Matrix,8> transforms{};
    for(unsigned i=0;i<source.bone_count;++i){
        camera::Matrix bone{};
        std::copy_n(source.bones+16*i,16,bone.begin());
        if(!affine(bone))return fail("Invalid actor bone transform");
        transforms[i]=camera::multiply(model,bone);
        if(!affine(transforms[i]))return fail("Invalid combined actor transform");
    }
    std::vector<mesh::JavaVertex> mapped; mapped.reserve(source.vertex_count);
    for(unsigned i=0;i<source.vertex_count;++i){
        auto const& v=source.vertices[i];mesh::JavaVertex o{};
        if(!finite(v.position,3)||(source.bone_count&&v.bone_index>=source.bone_count))
            return fail("Invalid native vertex position or bone index");
        auto const& m=source.bone_count?transforms[v.bone_index]:model;
        auto pos=transform(m,v.position,1);
        if(!finite(pos.data(),3))return fail("Nonfinite transformed surface position");
        o.position={pos[0],pos[1],pos[2],1};
        if(source.attributes&OPTLEVI_SURFACE_COLOR){
            if(!finite(v.color,4)||std::any_of(v.color,v.color+4,[](float x){return x<0||x>1;}))
                return fail("Invalid native surface color");
            std::copy_n(v.color,4,o.color.begin());
        }
        if(source.attributes&OPTLEVI_SURFACE_NORMAL){
            if(!finite(v.normal,3))return fail("Invalid native surface normal");
            o.normal=transform(m,v.normal,0);
            if(!mesh::unit(o.normal))return fail("Degenerate transformed normal");
        }
        if(source.attributes&OPTLEVI_SURFACE_UV){
            if(!finite(v.uv,2))return fail("Invalid native surface UV");
            if(source.packed_uv&&(v.uv[0]<0||v.uv[0]>1||v.uv[1]<0||v.uv[1]>1))
                return fail("Invalid packed hand UV");
            o.uv0={source.packed_uv?mesh::atlasUV(v.uv[0]):v.uv[0],
                   source.packed_uv?mesh::atlasUV(v.uv[1]):v.uv[1],0,1};
        }
        if(source.attributes&OPTLEVI_SURFACE_LIGHT){
            if(v.block_light>15||v.sky_light>15)return fail("Invalid explicit light levels");
            o.uv1={(v.block_light*16.0f+8.0f)/256.0f,
                   (v.sky_light*16.0f+8.0f)/256.0f,0,1};
        }
        if(source.attributes&OPTLEVI_SURFACE_ENTITY){
            if(!finite(v.entity,4))return fail("Invalid explicit Java material/entity attribute");
            std::copy_n(v.entity,4,o.entity.begin());
        }
        if(source.attributes&OPTLEVI_SURFACE_MID_UV){
            if(!finite(v.mid_uv,4))return fail("Invalid explicit midpoint UV");
            std::copy_n(v.mid_uv,4,o.midUV.begin());
        }
        if(source.attributes&OPTLEVI_SURFACE_TANGENT){
            if(!finite(v.tangent,4)||std::abs(std::abs(v.tangent[3])-1)>1e-5f)
                return fail("Invalid native tangent");
            auto t=transform(m,v.tangent,0);
            if(!mesh::unit(t))return fail("Degenerate transformed tangent");
            o.tangent={t[0],t[1],t[2],v.tangent[3]};
        }
        if(source.attributes&OPTLEVI_SURFACE_MID_BLOCK){
            if(!finite(v.mid_block,3))return fail("Invalid explicit Java mid-block attribute");
            std::copy_n(v.mid_block,3,o.midBlock.begin());
        }
        mapped.push_back(o);
    }
    std::vector<std::uint32_t> mappedIndices(source.indices,source.indices+source.index_count);
    if(std::any_of(mappedIndices.begin(),mappedIndices.end(),[&](auto i){return i>=mapped.size();}))
        return fail("Native surface index out of range");
    vertices=std::move(mapped);indices=std::move(mappedIndices);error.clear();return true;
}
}
