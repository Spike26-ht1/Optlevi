#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace modmenu::android::shaderbridge::buffermirror {
// Native CPU uploads and completed, revision-checked asynchronous snapshots.
// Names are meaningful only on the accepted EGL context. Foreign mutations
// conservatively invalidate a matching name in case EGL contexts share it.
class Mirror {
public:
    static constexpr std::size_t maxObject=4u*1024u*1024u;
    static constexpr std::size_t maxBytes=48u*1024u*1024u;
    static constexpr std::size_t maxFrameUpload=8u*1024u*1024u;
    struct Ticket {std::uintptr_t context=0;unsigned id=0;std::uint64_t revision=0;};
private:
    struct Entry {std::vector<unsigned char> bytes;std::uint64_t used=0;};
    mutable std::mutex mu;
    std::atomic<bool> ready_{false},active_{false};
    std::uintptr_t context_=0;
    std::unordered_map<unsigned,Entry> entries;
    std::unordered_map<unsigned,std::uint64_t> versions;
    std::unordered_set<unsigned> unsafe;
    std::size_t bytes_=0,frameUpload_=0;
    std::uint64_t revision_=0,stamp_=0,hits_=0,misses_=0,uploads_=0,snapshots_=0;
    bool overflow_=false;
    void erase(unsigned id){
        auto it=entries.find(id);
        if(it!=entries.end()){bytes_-=it->second.bytes.size();entries.erase(it);}
    }
    void clearData(){entries.clear();versions.clear();bytes_=0;++revision_;}
    std::uint64_t mutate(unsigned id){
        if(!id)return 0;
        if(versions.size()>=16384&&!versions.count(id))clearData();
        auto revision=++revision_;
        versions[id]=revision;return revision;
    }
    bool valid(Ticket const& t)const{
        auto it=versions.find(t.id);
        return active_&&ready_&&!overflow_&&t.context==context_&&t.id&&
            !unsafe.count(t.id)&&it!=versions.end()&&it->second==t.revision;
    }
    bool store(unsigned id,void const* data,std::size_t size){
        if(!data||!size||size>maxObject||unsafe.count(id)||overflow_)return false;
        erase(id);
        while((bytes_+size>maxBytes||entries.size()>=2048)&&!entries.empty()){
            auto oldest=std::min_element(entries.begin(),entries.end(),[](auto const& a,auto const& b){
                return a.second.used<b.second.used;
            });
            bytes_-=oldest->second.bytes.size();entries.erase(oldest);
        }
        try{
            Entry e;
            auto ptr=static_cast<unsigned char const*>(data);
            e.bytes.assign(ptr,ptr+size);e.used=++stamp_;
            entries.emplace(id,std::move(e));bytes_+=size;return true;
        }catch(...){erase(id);return false;}
    }
public:
    void configure(bool ready){ready_.store(ready,std::memory_order_release);}
    bool ready()const{return ready_.load(std::memory_order_acquire);}
    bool active()const{return active_.load(std::memory_order_acquire)&&ready();}
    void beginFrame(std::uintptr_t ctx,bool enabled){
        std::lock_guard lock(mu);
        if(ctx!=context_){clearData();unsafe.clear();overflow_=false;context_=ctx;}
        if(!enabled||!ready_||!ctx){
            if(active_)clearData();
            active_.store(false,std::memory_order_release);
        }else active_.store(true,std::memory_order_release);
        frameUpload_=0;
    }
    void invalidateAll(){
        if(!active())return;
        std::lock_guard lock(mu);clearData();
    }
    void invalidate(unsigned id){
        if(!active()||!id)return;
        std::lock_guard lock(mu);erase(id);mutate(id);
    }
    // Writable GPU bindings or a native writable mapping cannot be safely
    // mirrored. Keep that name ineligible until an observed same-context delete.
    void taint(unsigned id){
        if(!ready()||!id)return;
        std::lock_guard lock(mu);erase(id);mutate(id);
        if(unsafe.size()>=16384&&!unsafe.count(id)){overflow_=true;clearData();return;}
        unsafe.insert(id);
    }
    void deleted(std::uintptr_t ctx,unsigned id){
        if(!ready()||!id)return;
        std::lock_guard lock(mu);erase(id);mutate(id);
        if(ctx==context_)unsafe.erase(id);
    }
    void allocation(std::uintptr_t ctx,unsigned id,std::size_t size,void const* data){
        if(!active()||!id)return;
        std::lock_guard lock(mu);erase(id);mutate(id);
        if(ctx!=context_||!data||size>maxFrameUpload-frameUpload_||!size)return;
        if(store(id,data,size)){frameUpload_+=size;++uploads_;}
    }
    void update(std::uintptr_t ctx,unsigned id,std::size_t offset,std::size_t size,void const* data){
        if(!active()||!id)return;
        std::lock_guard lock(mu);mutate(id);
        auto it=entries.find(id);
        if(it==entries.end())return;
        if(ctx!=context_||!data||offset>it->second.bytes.size()||
           size>it->second.bytes.size()-offset||size>maxFrameUpload-frameUpload_){
            erase(id);return;
        }
        if(size){std::memcpy(it->second.bytes.data()+offset,data,size);frameUpload_+=size;}
        it->second.used=++stamp_;++uploads_;
    }
    Ticket ticket(std::uintptr_t ctx,unsigned id){
        if(!active()||!id)return {};
        std::lock_guard lock(mu);
        if(ctx!=context_||unsafe.count(id)||overflow_)return {};
        auto it=versions.find(id);
        auto rev=it==versions.end()?mutate(id):it->second;
        return {ctx,id,rev};
    }
    bool current(Ticket const& t){
        std::lock_guard lock(mu);return valid(t);
    }
    bool allCurrent(std::vector<Ticket> const& tickets){
        std::lock_guard lock(mu);
        return !tickets.empty()&&std::all_of(tickets.begin(),tickets.end(),[&](auto const& t){return valid(t);});
    }
    bool complete(Ticket const& t,void const* data,std::size_t size){
        std::lock_guard lock(mu);
        if(!valid(t)||!store(t.id,data,size))return false;
        ++snapshots_;return true;
    }
    bool read(std::uintptr_t ctx,unsigned id,std::size_t offset,std::size_t size,
              std::vector<unsigned char>& out){
        if(!active()||!id)return false;
        std::unique_lock lock(mu,std::try_to_lock);
        if(!lock.owns_lock())return false;
        auto it=entries.find(id);
        if(ctx!=context_||overflow_||it==entries.end()||unsafe.count(id)||
           offset>it->second.bytes.size()||size>it->second.bytes.size()-offset){
            ++misses_;return false;
        }
        try{out.assign(it->second.bytes.begin()+offset,it->second.bytes.begin()+offset+size);}
        catch(...){return false;}
        it->second.used=++stamp_;++hits_;return true;
    }
    std::uint64_t serial(){
        std::lock_guard lock(mu);return revision_;
    }
    std::string report(){
        std::lock_guard lock(mu);
        return "upload mirror="+std::string(ready_?(active_?"active":"idle"):"unavailable")+
            "; objects="+std::to_string(entries.size())+" bytes="+std::to_string(bytes_)+
            "; CPU uploads="+std::to_string(uploads_)+" async snapshots="+std::to_string(snapshots_)+
            "; read hits="+std::to_string(hits_)+" misses="+std::to_string(misses_)+
            "; excluded writable names="+std::to_string(unsafe.size())+
            (overflow_?"; safety limit reached":"");
    }
};
// Track only the objects used by a mesh. Unrelated uploads on other
// renderer threads cannot invalidate the capture. A mutation to ANY used
// buffer, including between two reads of the same interleaved VBO, does.
class ReadSet {
    Mirror& mirror_;
    std::uintptr_t context_;
    std::vector<Mirror::Ticket> tickets_;
public:
    ReadSet(Mirror& mirror,std::uintptr_t context):mirror_(mirror),context_(context){}
    bool read(unsigned id,std::size_t offset,std::size_t size,std::vector<unsigned char>& out){
        auto it=std::find_if(tickets_.begin(),tickets_.end(),[&](auto const& t){return t.id==id;});
        if(it==tickets_.end()){
            auto t=mirror_.ticket(context_,id);
            if(!t.id)return false;
            tickets_.push_back(t);
        }else if(!mirror_.current(*it))return false;
        return mirror_.read(context_,id,offset,size,out);
    }
    bool complete(){return mirror_.allCurrent(tickets_);}
};
inline Mirror mirror;
}
