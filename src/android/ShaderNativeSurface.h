#pragma once
#include "OptLeviWorldProvider.h"
#include "ShaderMeshMapping.h"
#include "ShaderCameraMath.h"
#include "ShaderLiveMesh.h"
#include <limits>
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
// Native affine transforms can contain nonuniform scale. Normals use
// inverse transpose; tangent directions use the forward linear transform.
inline bool transformNormal(camera::Matrix const& inverse,const float* v,mesh::V3& normal){
    for(unsigned row=0;row<3;++row)
        normal[row]=inverse[row*4]*v[0]+inverse[row*4+1]*v[1]+inverse[row*4+2]*v[2];
    return mesh::unit(normal);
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
    std::array<camera::Matrix,8> inverseNormals{};
    if(source.attributes&OPTLEVI_SURFACE_NORMAL){
        for(unsigned i=0;i<std::max(1u,source.bone_count);++i)
            if(!camera::invert(source.bone_count?transforms[i]:model,inverseNormals[i]))
                return fail("Singular native normal transform");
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
            if(!transformNormal(inverseNormals[source.bone_count?v.bone_index:0],v.normal,o.normal))return fail("Degenerate transformed normal");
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
            const float det=m[0]*(m[5]*m[10]-m[6]*m[9])-m[4]*(m[1]*m[10]-m[2]*m[9])+m[8]*(m[1]*m[6]-m[2]*m[5]);
            if(!std::isfinite(det)||std::abs(det)<1e-12f)return fail("Singular tangent transform");
            o.tangent={t[0],t[1],t[2],v.tangent[3]*(det<0?-1.0f:1.0f)};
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
namespace live=shaderbridge::livemesh;
// Gold Mine RenderChunk/Clouds variants use four instance matrix columns.
// Compiled vanilla materials use three rows instead; they are a separate contract.
inline bool instanceMatrix(live::Mesh const& mesh,unsigned instance,camera::Matrix& model){
    for(unsigned c=0;c<4;++c){
        auto* s=mesh.find("i_data"+std::to_string(c));
        if(!s||!s->layout.divisor||s->layout.components!=4||s->layout.integer)return false;
        auto* v=mesh.value(*s,0,instance);if(!v)return false;
        for(unsigned r=0;r<4;++r)model[c*4+r]=float((*v)[r]);
    }
    return affine(model);
}
// Actual Gold Mine compiled ESSL: i_data1,2,3 are affine rows,
// including translation in w. Reconstruct the column-major matrix.
inline bool instanceRows(live::Mesh const& mesh,unsigned instance,camera::Matrix& model){
    model={};model[15]=1.0f;
    for(unsigned r=0;r<3;++r){
        auto* s=mesh.find("i_data"+std::to_string(r+1));
        if(!s||!s->layout.divisor||s->layout.components!=4||s->layout.integer)return false;
        auto* v=mesh.value(*s,0,instance);if(!v)return false;
        for(unsigned c=0;c<4;++c)model[c*4+r]=float((*v)[c]);
    }
    return affine(model);
}
inline bool fromLive(live::Mesh const& source,OptLeviBoundSurfaceV1 const& contract,
                     unsigned instance,std::vector<OptLeviSurfaceVertexV1>& vertices,
                     std::vector<std::uint32_t>& indices,std::string& error){
    auto fail=[&](char const* e){error=e;return false;};
    const auto mask=contract.attributes;
    constexpr unsigned semanticMask=0x1f0u;
    if(!(mask&OPTLEVI_SURFACE_POSITION)||(mask&~0x1ffu)||contract.packed_uv>1||
       !finite(contract.uv_scale_offset,4)||instance>=source.instances||
       source.vertexCount()==0||source.vertexCount()>32768||source.indices.empty())
        return fail("Invalid bound surface contract");
    if(mask&semanticMask){
        if(!contract.semantic_vertices||contract.semantic_count!=source.vertexCount()*source.instances)
            return fail("Missing explicit native surface semantic attributes");
    }else if(contract.semantic_count)return fail("Unexpected native surface semantic payload");
    auto get=[&](char const* name,std::size_t i,unsigned n,float* out){
        auto* s=source.find(name);
        if(!s||s->layout.components<n)return false;
        auto* v=source.value(*s,i,instance);if(!v)return false;
        for(unsigned k=0;k<n;++k)out[k]=float((*v)[k]);
        return finite(out,n);
    };
    std::vector<OptLeviSurfaceVertexV1> mapped;
    std::vector<std::uint32_t> topology;
    std::vector<std::uint32_t> remap(source.vertexCount(),UINT32_MAX);
    topology.reserve(source.indices.size());
    for(auto i:source.indices){
        if(i>=remap.size())return fail("Native surface topology out of range");
        if(remap[i]==UINT32_MAX){
            OptLeviSurfaceVertexV1 v{};
            if(mask&semanticMask)v=contract.semantic_vertices[std::size_t(instance)*source.vertexCount()+i];
            if(!get("a_position",i,3,v.position))return fail("Missing native surface position");
            if((mask&OPTLEVI_SURFACE_COLOR)&&!get("a_color0",i,4,v.color))return fail("Missing native surface color");
            if((mask&OPTLEVI_SURFACE_NORMAL)&&!get("a_normal",i,3,v.normal))return fail("Missing native surface normal");
            if(mask&OPTLEVI_SURFACE_UV){
                if(!get("a_texcoord0",i,2,v.uv))return fail("Missing native surface UV");
                for(unsigned k=0;k<2;++k){
                    if(contract.packed_uv){
                        if(v.uv[k]<0||v.uv[k]>1)return fail("Invalid native packed UV");
                        v.uv[k]=mesh::atlasUV(v.uv[k]);
                    }
                    v.uv[k]=v.uv[k]*contract.uv_scale_offset[k]+contract.uv_scale_offset[k+2];
                }
                if(!finite(v.uv,2))return fail("Invalid transformed native UV");
            }
            v.bone_index=0;
            if(contract.transform==OPTLEVI_BOUND_BONES||contract.transform==OPTLEVI_BOUND_INSTANCE_ROWS_BONES){
                float bone=0;
                if(!get("a_indices",i,1,&bone)||bone<0||bone>=8||std::floor(bone)!=bone)
                    return fail("Invalid native actor bone index");
                v.bone_index=unsigned(bone);
            }
            remap[i]=std::uint32_t(mapped.size());mapped.push_back(v);
        }
        topology.push_back(remap[i]);
    }
    vertices=std::move(mapped);indices=std::move(topology);error.clear();return true;
}

}
