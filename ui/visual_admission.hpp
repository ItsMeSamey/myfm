#pragma once
#include <atomic>
#include <cstdint>

// Even generations admit work; odd generations are hidden. A queued job from
// before suspension stays stale even if it does not start until a later expose.
class VisualAdmission final {
    std::atomic<std::uint64_t> generation{0};
public:
    std::uint64_t ticket() const noexcept { return generation.load(std::memory_order_acquire); }
    bool open() const noexcept { return (ticket()&1)==0; }
    bool admits(std::uint64_t value) const noexcept { return (value&1)==0 && ticket()==value; }
    // One owner GUI thread writes; background workers only load.
    bool setOpen(bool exposed) noexcept {
        auto previous=ticket();
        if(((previous&1)==0)==exposed)return false;
        generation.store(previous+1,std::memory_order_release);
        return true;
    }
};
