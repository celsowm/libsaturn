#ifndef SATURN_GRAPHICS_3D_LIGHTING_BUMP_MATERIAL_HPP
#define SATURN_GRAPHICS_3D_LIGHTING_BUMP_MATERIAL_HPP

#include "src/graphics/3d/lighting/bump_asset.hpp"
#include "src/hal/vdp1/color_bank.hpp"

namespace saturn::graphics::bump {

/* Private, Master-only reference ownership policy. No direct MMIO.
 * Backend must serialize against every other VRAM/CRAM owner, return
 * unique valid resources on success and retain ownership on release
 * failure. Failed reserve/upload-pattern acquires nothing. Palette
 * upload may partially write on failure, but only within its fresh range.
 * Never call it outside the backend's validated publication window. */
struct MaterialBackend {
    void* user;
    sat_result_t (*upload_pattern)(void*,const AssetInfo&,const uint8_t*,uint16_t*);
    sat_result_t (*free_pattern)(void*,uint16_t,const AssetInfo&);
    sat_result_t (*reserve_palette)(void*,uint16_t,sat_vdp2_palette_range_t*);
    sat_result_t (*free_palette)(void*,sat_vdp2_palette_range_t);
    sat_result_t (*upload_palette)(void*,sat_vdp2_palette_range_t,const uint16_t*);
};

struct MaterialHandle { uint16_t slot; uint32_t generation; };
struct BindingHandle { uint16_t slot; uint32_t epoch; };
inline bool same(MaterialHandle a,MaterialHandle b) {
    return a.slot==b.slot&&a.generation==b.generation;
}
struct BindingView {
    sat_vdp1_texture_t pattern;
    sat_vdp2_palette_range_t range;
};
enum class FrameState:uint8_t { Idle,Collecting,Prepared,Ready,Pending,Displayed,Retiring };

/* Two generations with disjoint physical banks. Within a frame exact
 * material+palette equality shares one binding. Cross-frame reuse and
 * in-place writes are deliberately excluded from this reference.
 * Keep the context at a stable address; explicit teardown required. */
class MaterialContext {
public:
    static constexpr uint16_t max_materials=4, max_bindings=8;
    explicit MaterialContext(MaterialBackend backend):backend_(backend) {}
    MaterialContext(const MaterialContext&)=delete;
    MaterialContext& operator=(const MaterialContext&)=delete;

    sat_result_t create(const AssetInfo& a,const Entry* entries,
            const uint8_t* pixels,MaterialHandle* out) {
        if (!backend_valid()||!entries||!pixels||!out||!a.width||
            a.width>504u||(a.width&7u)||!a.height||a.height>255u||
            (a.capacity!=64u&&a.capacity!=128u)||!a.count||a.count>=a.capacity||
            a.pattern_bytes!=uint32_t(a.width)*a.height)
            return SAT_ERR_INVALID_ARG;
        for(uint16_t i=0;i<a.count;++i)if(!unit(entries[i].normal))return SAT_ERR_INVALID_ARG;
        bool opaque=false;
        for(uint32_t i=0;i<a.pattern_bytes;++i){
            if(pixels[i]>a.count)return SAT_ERR_INVALID_ARG;
            opaque|=pixels[i]!=0;
        }
        if(!opaque)return SAT_ERR_INVALID_ARG;
        for(uint16_t i=0;i<max_materials;++i){
            auto& m=materials_[i];
            if(m.live||m.generation==UINT32_MAX)continue;
            uint16_t srca=0;
            const auto r=backend_.upload_pattern(backend_.user,a,pixels,&srca);
            if(r!=SAT_OK)return r;
            m.info=a;m.srca=srca;
            for(uint16_t j=0;j<a.count;++j)m.entries[j]=entries[j];
            ++m.generation;m.live=true;
            *out={i,m.generation};return SAT_OK;
        }
        return SAT_ERR_CAPACITY;
    }

    sat_result_t destroy(MaterialHandle handle) {
        auto* m=find(handle);
        if(!m)return SAT_ERR_NOT_FOUND;
        for(const auto& f:frames_)for(uint16_t i=0;i<f.count;++i)
            if(f.bindings[i].range.count&&same(f.bindings[i].material,handle))return SAT_ERR_BUSY;
        const auto r=backend_.free_pattern(backend_.user,m->srca,m->info);
        if(r!=SAT_OK)return r;
        m->live=false;return SAT_OK;
    }

    sat_result_t begin() {
        if(!backend_valid())return SAT_ERR_NOT_INITIALIZED;
        if(active()||find_state(FrameState::Retiring))return SAT_ERR_BUSY;
        if(epoch_==UINT32_MAX)return SAT_ERR_CAPACITY;
        auto* f=find_state(FrameState::Idle);
        if(!f)return SAT_ERR_BUSY;
        f->epoch=++epoch_;f->count=0;f->serial=0;
        f->state=FrameState::Collecting;return SAT_OK;
    }

    sat_result_t bind(MaterialHandle handle,const Light& light,BindingHandle* out) {
        auto* f=find_state(FrameState::Collecting);
        if(!f)return SAT_ERR_BUSY;
        if(!out)return SAT_ERR_INVALID_ARG;
        const auto* m=find(handle);
        if(!m)return SAT_ERR_NOT_FOUND;
        uint16_t palette[128];
        const auto r=build_palette(m->entries,m->info.count,m->info.capacity,light,palette);
        if(r!=SAT_OK)return r;
        for(uint16_t i=0;i<f->count;++i){
            const auto& b=f->bindings[i];
            if(!same(b.material,handle))continue;
            bool equal=true;
            for(uint16_t j=0;j<m->info.capacity;++j)equal&=b.words[j]==palette[j];
            if(equal){*out={i,f->epoch};return SAT_OK;}
        }
        if(f->count==max_bindings)return SAT_ERR_CAPACITY;
        sat_vdp2_palette_range_t range{};
        const auto reserved=backend_.reserve_palette(backend_.user,m->info.capacity,&range);
        if(reserved!=SAT_OK)return reserved;
        // Backend guarantees a valid, uniquely owned range including
        // exclusion of the Type-0 normal-shadow code.
        auto& b=f->bindings[f->count];
        b.material=handle;b.range=range;b.uploaded=false;
        for(uint16_t j=0;j<m->info.capacity;++j)b.words[j]=palette[j];
        *out={f->count++,f->epoch};return SAT_OK;
    }

    sat_result_t seal() {
        auto* f=find_state(FrameState::Collecting);
        if(!f)return SAT_ERR_BUSY;
        f->state=FrameState::Prepared;return SAT_OK;
    }

    /* Upload fresh banks only. On a partial failure, retain every range;
     * retry just incomplete writes or abort after command rollback.
     * No binding is exposed for drawing until all uploads succeed. */
    sat_result_t upload() {
        auto* f=find_state(FrameState::Prepared);
        if(!f)return SAT_ERR_BUSY;
        for(uint16_t i=0;i<f->count;++i){
            auto& b=f->bindings[i];
            if(b.uploaded)continue;
            const auto r=backend_.upload_palette(backend_.user,b.range,b.words);
            if(r!=SAT_OK)return r;
            b.uploaded=true;
        }
        f->state=FrameState::Ready;return SAT_OK;
    }

    sat_result_t view(BindingHandle handle,BindingView* out) {
        if(!out)return SAT_ERR_INVALID_ARG;
        const auto* f=find_state(FrameState::Ready);
        if(!f||f->epoch!=handle.epoch||handle.slot>=f->count)return SAT_ERR_NOT_FOUND;
        const auto& b=f->bindings[handle.slot];
        const auto* m=find(b.material);
        if(!m)return SAT_ERR_NOT_FOUND;
        sat_vdp1_texture_t t{};
        t.srca=m->srca;t.width=m->info.width;t.height=m->info.height;
        t.valid=1;t.format=SAT_VDP1_TEXTURE_INDEXED8;
        *out={t,b.range};return SAT_OK;
    }

    /* Caller must pass the serial of an actually submitted complete list.
     * No further mutation of this generation; timeout is NOT retirement. */
    sat_result_t mark_submitted(uint32_t serial) {
        auto* f=find_state(FrameState::Ready);
        const auto* displayed=find_state(FrameState::Displayed);
        if(!f)return SAT_ERR_BUSY;
        if(!serial||(displayed&&displayed->serial==serial))return SAT_ERR_INVALID_ARG;
        f->serial=serial;f->state=FrameState::Pending;return SAT_OK;
    }

    /* Only after the actual framebuffer swap has settled, not merely
     * requested, may the previous displayed generation retire.
     * Release failure is retryable and does not undo presentation. */
    sat_result_t confirm_presented(uint32_t serial) {
        auto* f=find_state(FrameState::Pending);
        if(!f||f->serial!=serial)return SAT_ERR_INVALID_ARG;
        auto* old=find_state(FrameState::Displayed);
        if(old)old->state=FrameState::Retiring;
        f->state=FrameState::Displayed;
        return reap();
    }

    /* Only if caller has rolled back any staged commands and proved that
     * no submitted list can reference the aborted generation. */
    sat_result_t abort_unsubmitted() {
        auto* f=active();
        if(!f||f->state==FrameState::Pending)return SAT_ERR_BUSY;
        f->state=FrameState::Retiring;return reap();
    }

    /* Explicit shutdown: caller proves an unrelated replacement framebuffer
     * is displayed and no staged/submitted list references these banks. */
    sat_result_t retire_displayed() {
        if(active())return SAT_ERR_BUSY;
        auto* f=find_state(FrameState::Displayed);
        if(f)f->state=FrameState::Retiring;
        return reap();
    }

    sat_result_t reap() {
        for(auto& f:frames_){
            if(f.state!=FrameState::Retiring)continue;
            for(uint16_t i=0;i<f.count;++i){
                auto& b=f.bindings[i];
                if(!b.range.count)continue;
                const auto r=backend_.free_palette(backend_.user,b.range);
                if(r!=SAT_OK)return r;
                b.range={};
            }
            f.count=0;f.state=FrameState::Idle;
        }
        return SAT_OK;
    }

private:
    struct Material {
        bool live=false;uint32_t generation=0;
        AssetInfo info{};uint16_t srca=0;Entry entries[127]{};
    };
    struct Binding {
        MaterialHandle material{};sat_vdp2_palette_range_t range{};
        bool uploaded=false;uint16_t words[128]{};
    };
    struct Frame {
        FrameState state=FrameState::Idle;
        uint32_t epoch=0,serial=0;uint16_t count=0;
        Binding bindings[max_bindings]{};
    };
    MaterialBackend backend_;
    uint32_t epoch_=0;
    Material materials_[max_materials]{};
    Frame frames_[2]{};
    bool backend_valid() const {
        return backend_.upload_pattern&&backend_.free_pattern&&backend_.reserve_palette&&
            backend_.free_palette&&backend_.upload_palette;
    }
    Material* find(MaterialHandle h) {
        if(h.slot>=max_materials||!h.generation)return nullptr;
        auto& m=materials_[h.slot];
        return m.live&&m.generation==h.generation?&m:nullptr;
    }
    Frame* find_state(FrameState state) {
        for(auto& f:frames_)if(f.state==state)return &f;
        return nullptr;
    }
    Frame* active() {
        for(auto& f:frames_)if(f.state==FrameState::Collecting||
            f.state==FrameState::Prepared||f.state==FrameState::Ready||
            f.state==FrameState::Pending)return &f;
        return nullptr;
    }
};
} // namespace saturn::graphics::bump
#endif
