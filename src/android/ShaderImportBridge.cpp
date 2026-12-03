#include "ShaderImportBridge.h"
#include "ShaderDiagnostics.h"
#include "platform/Jni.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <jni.h>
#include <atomic>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>
#include <chrono>
#include <thread>
#include <exception>

namespace modmenu::android::shaderimport {
namespace {
namespace fs = std::filesystem;
std::atomic<bool> enabled{false};
std::atomic<bool> registered{false};
std::atomic<bool> pending{false};
std::atomic<bool> working{false};
std::atomic<bool> pickerActive{false},returnRequested{false};
std::mutex workerMutex,catalogMutex;
using Pack=optlevi::engine::shaderpack::Pack;
std::vector<std::shared_ptr<const Pack>> catalog;
std::vector<fs::path> candidates;
void publish(std::shared_ptr<const Pack> p){
    std::lock_guard lock(catalogMutex);
    for(auto& old:catalog)if(old->name==p->name){old=std::move(p);return;}
    if(catalog.size()<128)catalog.push_back(std::move(p));
}
std::thread importWorker;
std::mutex resultMutex;
Result lastResult;
bool hasResult=false;
constexpr std::uintmax_t kMaxPackSize=64ULL*1024*1024;

std::string str(JNIEnv* env,jstring value) {
    if(!value) return {};
    const char* ptr=env->GetStringUTFChars(value,nullptr);
    if(!ptr)return {};
    std::string s(ptr);
    env->ReleaseStringUTFChars(value,ptr);
    return s;
}

void report(bool ok,std::string message) {
    std::lock_guard lock(resultMutex);
    shaderdiagnostics::record("Shader import",message);
    lastResult={ok,std::move(message)};
    hasResult=true;
}

bool ends(std::string const& s,std::string const& ext) {
    if(s.size()<ext.size())return false;
    auto begin=s.end()-static_cast<std::ptrdiff_t>(ext.size());
    return std::equal(begin,s.end(),ext.begin(),ext.end(),
                      [](char a,char b){return std::tolower((unsigned char)a)==b;});
}

std::string safeName(std::string const& display) {
    std::string name=fs::path(display).filename().string();
    if(name.size()>120) name=name.substr(name.size()-120);
    for(char& c:name)if(!(std::isalnum((unsigned char)c)||c=='.'||c=='-'||c=='_'))
        c='_';
    if(name.empty()||name.front()=='.'||name==".."||name.find("..")!=std::string::npos)
        return {};
    return name;
}

bool isZip(fs::path const& file) {
    std::ifstream in(file,std::ios::binary);
    char sig[4]{};
    in.read(sig,4);
    return in.gcount()==4 && sig[0]=='P' && sig[1]=='K' &&
           ((sig[2]==3 && sig[3]==4)||(sig[2]==5 && sig[3]==6));
}

// The system Documents picker delivers a temporary file from
// <launcher cache>/preloader_documents, and deletes that file as soon as
// this JNI callback returns. A large synchronous copy here blocks the
// Android main thread; on lower-end devices it can cause ANR/process death.
//
// Move the temporary file to a uniquely named staging file on the SAME
// filesystem, then return immediately. A native worker copies it into
// OptLevi/shaderpacks off the Android UI and game's GL render threads.
static void importOnWorker(fs::path staging,std::string name,bool removeSource=true) noexcept {
    try {
        std::error_code ec;
        auto size=fs::file_size(staging,ec);
        if(ec||size==0||size>kMaxPackSize) {
            report(false,"Staged shader pack is unreadable or exceeds 64 MB");
        } else {
            auto directory=paths::selfDir()/"shaderpacks";
            fs::create_directories(directory,ec);
            if(ec){
                report(false,"Cannot create shaderpacks: "+ec.message());
            }else{
                std::string stem=name;
                std::string extension;
                if(ends(name,".material.bin")) {
                    extension=name.substr(name.size()-13);
                    stem=name.substr(0,name.size()-13);
                }else {
                    auto dot=name.rfind('.');
                    if(dot!=std::string::npos){
                        stem=name.substr(0,dot);extension=name.substr(dot);
                    }
                }
                fs::path target=directory/name;
                for(unsigned n=1;!ec&&fs::exists(target,ec)&&n<1000;n++)
                    target=directory/(stem+"-"+std::to_string(n)+extension);
                if(ec||fs::exists(target,ec)){
                    report(false,"Cannot choose unique imported filename");
                } else {
                    auto partial=target;partial+=".partial";
                    fs::copy_file(staging,partial,fs::copy_options::none,ec);
                    if(!ec&&fs::file_size(partial,ec)==size&&!ec){
                        fs::rename(partial,target,ec);
                    }else if(!ec)ec=std::make_error_code(std::errc::io_error);
                    if(ec){
                        std::error_code ignored;
                        fs::remove(partial,ignored);
                        report(false,"Failed to copy shader pack to OptLevi");
                    } else {
                        auto pack=optlevi::engine::shaderpack::inspectZip(target);
                        publish(pack);
                        report(true,"Imported "+pack->name+(pack->executable()?" — ready for JSE validation":" — "+pack->reason));
                        shaderdiagnostics::record("JSE inventory",pack->name+" "+pack->inventory);
                    }
                }
            }
        }
    } catch(std::exception const& ex) {
        report(false,std::string("Shader import exception: ")+ex.what());
    } catch(...) {
        report(false,"Unexpected shader import error");
    }
    std::error_code ignored;
    if(removeSource)fs::remove(staging,ignored);
    working.store(false);
}

void JNICALL received(JNIEnv* env,jclass,jboolean success,jstring path,
                      jstring displayName,jstring error) {
    // JNI entrypoints may not propagate C++ exceptions into the JVM.
    // Consume the pending picker flag before handling duplicate deliveries.
    std::lock_guard workerLock(workerMutex);
    if(!enabled.load()||!pending.exchange(false))return;
    struct Return {~Return(){pickerActive=false;returnRequested=true;}} resume;
    try {
        if(success!=JNI_TRUE){
            std::string message=str(env,error);
            report(false,message.empty()?"Import cancelled":message);
            return;
        }
        auto name=safeName(str(env,displayName));
        if(name.empty()||!ends(name,".zip")){
            report(false,"Choose a shader pack .zip");
            return;
        }
        fs::path input(str(env,path));
        std::error_code ec;
        // Accept only the private cache file furnished by the launcher,
        // never an arbitrary JNI path or a user-selected symlink.
        if(input.parent_path().filename()!="preloader_documents"||
           fs::is_symlink(input,ec)||ec||!fs::is_regular_file(input,ec)||ec){
            report(false,"Picker did not return a safe temporary file");
            return;
        }
        auto size=fs::file_size(input,ec);
        if(ec||size==0||size>kMaxPackSize){
            report(false,"File empty or larger than 64 MB");
            return;
        }
        if((ends(name,".zip")||ends(name,".mcpack"))&&!isZip(input)){
            report(false,"Chosen file is not a valid ZIP archive");
            return;
        }
        if(working.load()){
            report(false,"Another shader import is still in progress");
            return;
        }
        // A completed worker must be joined before reassigning std::thread.
        if(importWorker.joinable())importWorker.join();
        auto nonce=std::chrono::steady_clock::now().time_since_epoch().count();
        fs::path staging=input.parent_path()/
            ("optlevi_stage_"+std::to_string(nonce)+".tmp");
        fs::rename(input,staging,ec);
        if(ec){
            report(false,"Cannot stage Android picker file: "+ec.message());
            return;
        }
        working.store(true);
        try {
            importWorker=std::thread([staging,name](){
                importOnWorker(staging,name);
            });
        }catch(std::exception const& ex){
            working.store(false);
            std::error_code ignored;
            fs::remove(staging,ignored);
            report(false,std::string("Cannot start import worker: ")+ex.what());
        }
    } catch(std::exception const& ex) {
        report(false,std::string("Android import callback failed: ")+ex.what());
    } catch(...) {
        report(false,"Unexpected error during Android file import");
    }
}

} // namespace

bool install() {
    // No Activity transition or JNI registration in the default import path.
    // Leave launcher-owned document callback intact.
    bool ok=true;
    enabled.store(true);
    registered.store(false);
    if(ok){
        std::lock_guard lock(workerMutex);
        if(!importWorker.joinable()){
            working=true;
            try{importWorker=std::thread([]{
                try{
                    std::error_code ec;
                    auto directory=paths::selfDir()/"shaderpacks";
                    fs::create_directories(directory,ec);
                    unsigned count=0;
                    for(fs::directory_iterator it(directory,ec),end;!ec&&it!=end&&count<128;it.increment(ec)){
                        std::error_code typeError;
                        if(it->is_symlink(typeError)||typeError||!it->is_regular_file(typeError)||typeError||!ends(it->path().filename().string(),".zip"))continue;
                        publish(optlevi::engine::shaderpack::inspectZip(it->path()));++count;
                    }
                }catch(...){report(false,"Could not refresh shader pack catalog");}
                working=false;
            });}catch(...){working=false;}
        }
    }
    modmenu::log::info("OptLevi in-game ZIP importer ready");
    return ok;
}

void uninstall() {
    // The launcher holds a callback into this module after RegisterNatives.
    // Do not unregister the whole PreloaderInput class: that would break
    // the launcher touch/keyboard JNI functions.
    enabled.store(false);
    pending.store(false);pickerActive=false;returnRequested=false;
    std::lock_guard lock(workerMutex);
    if(importWorker.joinable())importWorker.join();
}

bool available(){return enabled.load();}
bool busy(){return working.load()||pending.load()||pickerActive.load();}
bool pickerOpen(){return pickerActive.load();}
bool takeReturnRequest(){return returnRequested.exchange(false);}
std::vector<std::shared_ptr<const Pack>> packs(){std::lock_guard lock(catalogMutex);return catalog;}

bool deletePack(std::shared_ptr<const Pack> const& pack,std::string& error){
    std::lock_guard worker(workerMutex);
    if(!pack||!available()||busy()){error="Shader catalog busy";return false;}
    std::lock_guard lock(catalogMutex);
    auto it=std::find(catalog.begin(),catalog.end(),pack);
    if(it==catalog.end()||safeName(pack->name)!=pack->name||!ends(pack->name,".zip")){
        error="Not an imported shader pack";return false;
    }
    auto file=paths::selfDir()/"shaderpacks"/pack->name;
    std::error_code ec;
    auto status=fs::symlink_status(file,ec);
    if(ec||!fs::is_regular_file(status)){error="Imported ZIP missing or not a regular file";return false;}
    if(!fs::remove(file,ec)||ec){error="Unable to delete imported ZIP: "+ec.message();return false;}
    catalog.erase(it);
    shaderdiagnostics::record("JSE catalog","Deleted "+pack->name);
    return true;
}

std::string localDirectory(){return (paths::selfDir()/"imports").string();}
std::vector<fs::path> localFiles(){std::lock_guard lock(catalogMutex);return candidates;}
void scanLocal(){
    std::lock_guard lock(workerMutex);
    if(!available()||busy())return;
    if(importWorker.joinable())importWorker.join();
    working=true;
    try{importWorker=std::thread([]{
        try{
            std::vector<fs::path> list;
            std::error_code ec;
            auto local=paths::selfDir()/"imports";
            fs::create_directories(local,ec);
            for(auto const& root:{local,fs::path("/storage/emulated/0/Download")}){
                ec.clear();unsigned visited=0;
                for(fs::directory_iterator it(root,ec),end;!ec&&it!=end&&visited<2048&&list.size()<128;it.increment(ec),++visited){
                    std::error_code err;
                    if(it->is_symlink(err)||err||!it->is_regular_file(err)||err||!ends(it->path().filename().string(),".zip"))continue;
                    std::ifstream f(it->path(),std::ios::binary);
                    if(f)list.push_back(it->path());
                }
            }
            std::sort(list.begin(),list.end());
            {std::lock_guard l(catalogMutex);candidates=std::move(list);}
        }catch(...){report(false,"Unable to scan import folders");}
        working=false;
    });}catch(...){working=false;report(false,"Unable to start file scan");}
}
bool importLocal(fs::path const& path){
    std::lock_guard lock(workerMutex);
    if(!available()||busy())return false;
    {std::lock_guard l(catalogMutex);if(std::find(candidates.begin(),candidates.end(),path)==candidates.end())return false;}
    auto name=safeName(path.filename().string());
    if(name.empty()||!ends(name,".zip"))return false;
    if(importWorker.joinable())importWorker.join();
    working=true;
    try{importWorker=std::thread([path,name]{
        std::error_code ec;
        if(fs::is_symlink(path,ec)||ec||!fs::is_regular_file(path,ec)||ec||!isZip(path)){
            report(false,"Unreadable ZIP");working=false;return;
        }
        importOnWorker(path,name,false);
    });}catch(...){working=false;return false;}
    return true;
}
bool openPicker(){return false;} // External Activity launch disabled after device crash report.
bool consumeResult(Result& result) {
    std::lock_guard lock(resultMutex);
    if(!hasResult)return false;
    result=std::move(lastResult);
    hasResult=false;
    return true;
}
} // namespace modmenu::android::shaderimport
