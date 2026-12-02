#pragma once
#include <algorithm>
#include <chrono>
#include <cstddef>

namespace modmenu::android::shaderbridge::replaybudget {
// Experimental partial-world path only. The normal game draw must always
// proceed, even when a shader cannot produce a frame. A CPU time budget
// bounds scheduling, not the duration of an individual driver call.
struct FrameBudget {
    using Clock=std::chrono::steady_clock;
    static constexpr unsigned maxAttempts=8,maxFaces=2048,maxBatchFaces=512;
    static constexpr auto captureBudget=std::chrono::milliseconds(5);
    static constexpr auto slowBudget=std::chrono::milliseconds(24);
    unsigned attempts=0,faces=0;
    Clock::duration work{};
    bool limited=false;
    unsigned reserve(unsigned requested){
        if(!requested||attempts>=maxAttempts||faces>=maxFaces||work>=captureBudget){
            limited=true;return 0;
        }
        auto n=std::min({requested,maxBatchFaces,maxFaces-faces});
        ++attempts;faces+=n;limited|=n<requested;return n;
    }
    void add(Clock::duration elapsed){work+=elapsed;if(work>=captureBudget)limited=true;}
    bool slow()const{return work>=slowBudget;}
};
}
