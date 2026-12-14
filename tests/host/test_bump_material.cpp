#include <cassert>
#include <cstdio>
#include <cstring>
#include "src/graphics/3d/lighting/bump_material.hpp"
using namespace saturn::graphics::bump;

struct Fake {
    bool occupied[32]{};
    uint16_t colors[32][64]{};
    unsigned pattern_uploads=0, pattern_frees=0, uploads=0, frees=0;
    bool fail_pattern=false, fail_reserve=false, fail_upload=false,fail_free=false;
    static sat_result_t pattern(void* u,const AssetInfo&,const uint8_t*,uint16_t* srca){
        auto& f=*static_cast<Fake*>(u);
        if(f.fail_pattern)return SAT_ERR_IO;
        *srca=static_cast<uint16_t>(0x5000u+64u*f.pattern_uploads++);
        return SAT_OK;
    }
    static sat_result_t drop_pattern(void* u,uint16_t,const AssetInfo&){
        ++static_cast<Fake*>(u)->pattern_frees;return SAT_OK;
    }
    static unsigned slot(sat_vdp2_palette_range_t r){return (r.bank-1u)*4u+r.code/64u;}
    static sat_result_t reserve(void* u,uint16_t count,sat_vdp2_palette_range_t* r){
        auto& f=*static_cast<Fake*>(u);
        if(f.fail_reserve)return SAT_ERR_CAPACITY;
        for(unsigned i=0;i<27;i+=count/64u){
            if(f.occupied[i]||(count==128&&(i+1>=27||f.occupied[i+1])))continue;
            f.occupied[i]=true;
            if(count==128)f.occupied[i+1]=true;
            *r={uint16_t(1+i/4),uint16_t((i%4)*64),count};return SAT_OK;
        }
        return SAT_ERR_CAPACITY;
    }
    static sat_result_t drop(void* u,sat_vdp2_palette_range_t r){
        auto& f=*static_cast<Fake*>(u);
        if(f.fail_free)return SAT_ERR_IO;
        unsigned i=slot(r);assert(f.occupied[i]);f.occupied[i]=false;
        if(r.count==128){assert(f.occupied[i+1]);f.occupied[i+1]=false;}
        ++f.frees;return SAT_OK;
    }
    static sat_result_t upload(void* u,sat_vdp2_palette_range_t r,const uint16_t* words){
        auto& f=*static_cast<Fake*>(u);unsigned i=slot(r);assert(f.occupied[i]);
        std::memcpy(f.colors[i],words,128);
        if(r.count==128)std::memcpy(f.colors[i+1],words+64,128);
        if(f.fail_upload)return SAT_ERR_IO;
        ++f.uploads;return SAT_OK;
    }
    MaterialBackend backend(){return {this,pattern,drop_pattern,reserve,drop,upload};}
};
static constexpr AssetInfo asset{8,1,64,1,8};
static constexpr Entry entry{255,100,40,{0,0,kOne}};
static constexpr uint8_t pixels[8]={0,1,1,1,1,1,1,1};
static constexpr Light bright{{0,0,kOne},{0,0,kOne},0,kOne,0,16,2};
static constexpr Light dark{{0,0,-kOne},{0,0,0},0,kOne,0,16,2};

static void generations(){
    Fake f;MaterialContext c(f.backend());MaterialHandle m{};
    assert(c.create(asset,&entry,pixels,&m)==SAT_OK&&f.pattern_uploads==1);
    assert(c.begin()==SAT_OK);
    BindingHandle a{},b{},same_a{};
    assert(c.bind(m,bright,&a)==SAT_OK);
    assert(c.bind(m,bright,&same_a)==SAT_OK&&a.slot==same_a.slot&&a.epoch==same_a.epoch);
    assert(c.bind(m,dark,&b)==SAT_OK&&a.slot!=b.slot);
    assert(c.destroy(m)==SAT_ERR_BUSY);
    assert(c.seal()==SAT_OK);
    BindingView av{},bv{};
    assert(c.view(a,&av)==SAT_ERR_NOT_FOUND);
    assert(c.upload()==SAT_OK&&f.uploads==2);
    assert(c.view(a,&av)==SAT_OK&&c.view(b,&bv)==SAT_OK);
    assert(av.pattern.srca==bv.pattern.srca&&Fake::slot(av.range)!=Fake::slot(bv.range));
    unsigned old=Fake::slot(av.range);
    uint16_t before[64];std::memcpy(before,f.colors[old],sizeof before);
    assert(c.mark_submitted(1)==SAT_OK&&c.abort_unsubmitted()==SAT_ERR_BUSY);
    assert(c.confirm_presented(9)==SAT_ERR_INVALID_ARG&&c.begin()==SAT_ERR_BUSY);
    assert(c.confirm_presented(1)==SAT_OK&&f.frees==0);
    assert(c.begin()==SAT_OK);
    BindingHandle next{};
    assert(c.bind(m,dark,&next)==SAT_OK&&next.epoch!=a.epoch);
    assert(c.seal()==SAT_OK&&c.upload()==SAT_OK);
    assert(c.view(a,&av)==SAT_ERR_NOT_FOUND&&c.view(next,&bv)==SAT_OK);
    assert(Fake::slot(bv.range)!=old);
    assert(std::memcmp(before,f.colors[old],sizeof before)==0);
    assert(c.mark_submitted(2)==SAT_OK);
    assert(f.frees==0&&c.destroy(m)==SAT_ERR_BUSY);
    f.fail_free=true;
    assert(c.confirm_presented(2)==SAT_ERR_IO&&c.begin()==SAT_ERR_BUSY);
    f.fail_free=false;
    assert(c.reap()==SAT_OK&&f.frees==2);
    assert(c.destroy(m)==SAT_ERR_BUSY);
    assert(c.retire_displayed()==SAT_OK&&f.frees==3);
    assert(c.destroy(m)==SAT_OK&&f.pattern_frees==1);
    MaterialHandle again{};
    assert(c.create(asset,&entry,pixels,&again)==SAT_OK);
    assert(again.slot==m.slot&&again.generation!=m.generation);
    assert(c.destroy(m)==SAT_ERR_NOT_FOUND&&c.destroy(again)==SAT_OK);
}

static void failures(){
    Fake f;MaterialContext c(f.backend());MaterialHandle m{9,9};
    f.fail_pattern=true;
    assert(c.create(asset,&entry,pixels,&m)==SAT_ERR_IO&&m.generation==9);
    f.fail_pattern=false;
    assert(c.create(asset,&entry,pixels,&m)==SAT_OK);
    assert(c.begin()==SAT_OK);BindingHandle h{9,9};
    f.fail_reserve=true;
    assert(c.bind(m,bright,&h)==SAT_ERR_CAPACITY&&h.epoch==9);
    f.fail_reserve=false;
    for(unsigned i=0;i<8;++i){
        auto l=bright;l.diffuse=uint16_t(i*2048u);
        assert(c.bind(m,l,&h)==SAT_OK);
    }
    assert(c.bind(m,bright,&h)==SAT_ERR_CAPACITY);
    assert(c.seal()==SAT_OK);
    f.fail_upload=true;
    assert(c.upload()==SAT_ERR_IO&&c.mark_submitted(1)==SAT_ERR_BUSY);
    f.fail_upload=false;
    assert(c.upload()==SAT_OK&&f.uploads==8);
    assert(c.abort_unsubmitted()==SAT_OK&&f.frees==8);
    assert(c.destroy(m)==SAT_OK);
    for(bool used:f.occupied)assert(!used);
}
static void double_buffer_128(){
    Fake f;MaterialContext c(f.backend());MaterialHandle m{};
    auto a=asset;a.capacity=128;
    assert(c.create(a,&entry,pixels,&m)==SAT_OK);
    for(unsigned frame=1;frame<=2;++frame){
        assert(c.begin()==SAT_OK);
        for(unsigned i=0;i<6;++i){
            auto l=bright;l.diffuse=uint16_t((i+frame)*2048u);
            BindingHandle h{};
            assert(c.bind(m,l,&h)==SAT_OK);
        }
        assert(c.seal()==SAT_OK&&c.upload()==SAT_OK);
        assert(c.mark_submitted(frame)==SAT_OK&&c.confirm_presented(frame)==SAT_OK);
    }
    assert(f.pattern_uploads==1&&f.uploads==12&&f.frees==6);
    assert(c.retire_displayed()==SAT_OK&&c.destroy(m)==SAT_OK&&f.frees==12);
    for(bool used:f.occupied)assert(!used);
}
int main(){
    generations();failures();double_buffer_128();
    std::printf("PASS: test_bump_material.cpp; context size on host=%zu bytes\n",sizeof(MaterialContext));
}
