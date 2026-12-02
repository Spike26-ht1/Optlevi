#pragma once
// Observation-only native RenderLevel/EGL thread correlation.
// No game pointers, thread identifiers, or world coordinates are exported.
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

namespace modmenu::android::shaderbridge {
class WorldThreadCorrelation {
    std::atomic<std::uint64_t> firstLevel_{0},secondLevel_{0};
    std::atomic<std::uint64_t> levelWithEgl_{0},levelWithoutEgl_{0};
    std::atomic<std::uint64_t> drawSampleMatchesLevel_{0},drawSampleDifferent_{0};
    std::atomic<std::uint64_t> drawSampleBeforeLevel_{0},additionalLevelThreads_{0};
    static std::uint64_t threadToken(){
        auto token=std::uint64_t(std::hash<std::thread::id>{}(std::this_thread::get_id()));
        return token?token:1u;
    }
public:
    void onLevelEntry(bool eglContextCurrent){
        if(eglContextCurrent)levelWithEgl_.fetch_add(1,std::memory_order_relaxed);
        else levelWithoutEgl_.fetch_add(1,std::memory_order_relaxed);
        auto token=threadToken();
        auto first=firstLevel_.load(std::memory_order_relaxed);
        if(!first){
            std::uint64_t zero=0;
            firstLevel_.compare_exchange_strong(zero,token,std::memory_order_relaxed);
            first=firstLevel_.load(std::memory_order_relaxed);
        }
        if(token==first)return;
        auto second=secondLevel_.load(std::memory_order_relaxed);
        if(!second){
            std::uint64_t zero=0;
            secondLevel_.compare_exchange_strong(zero,token,std::memory_order_relaxed);
            second=secondLevel_.load(std::memory_order_relaxed);
        }
        if(token!=second)additionalLevelThreads_.fetch_add(1,std::memory_order_relaxed);
    }
    // Invoked for a bounded number of actual GLES-state samples per frame.
    void onAcceptedDrawSample(){
        auto token=threadToken();
        const auto first=firstLevel_.load(std::memory_order_relaxed);
        const auto second=secondLevel_.load(std::memory_order_relaxed);
        if(!first){
            drawSampleBeforeLevel_.fetch_add(1,std::memory_order_relaxed);
        }else if(token==first||(second&&token==second)){
            drawSampleMatchesLevel_.fetch_add(1,std::memory_order_relaxed);
        }else{
            drawSampleDifferent_.fetch_add(1,std::memory_order_relaxed);
        }
    }
    std::string report() const {
        return "RenderLevel/EGL thread correlation (sampled, no thread IDs):"+
          std::string("\n  callbackWithEglContext=")+
          std::to_string(levelWithEgl_.load(std::memory_order_relaxed))+
          " callbackWithoutEglContext="+
          std::to_string(levelWithoutEgl_.load(std::memory_order_relaxed))+
          "\n  acceptedDrawSamplesSameLevelThread="+
          std::to_string(drawSampleMatchesLevel_.load(std::memory_order_relaxed))+
          " differentThread="+
          std::to_string(drawSampleDifferent_.load(std::memory_order_relaxed))+
          " beforeLevelCallback="+
          std::to_string(drawSampleBeforeLevel_.load(std::memory_order_relaxed))+
          " additionalLevelThreadCallbacks="+
          std::to_string(additionalLevelThreads_.load(std::memory_order_relaxed))+
          "\n  NOTE: thread overlap does NOT verify opaque/deferred phase";
    }
};
}
