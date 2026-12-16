#include "scene.h"

SceneBuffer& SceneBuffer::instance() {
    static SceneBuffer buffer;
    return buffer;
}

void SceneBuffer::publish(const SceneSnapshot& snap) {
    AcquireSRWLockExclusive(&lock_);
    SceneSnapshot& slot = ring_[count_ % kRing];
    slot = snap;
    slot.sequence = count_;
    slot.valid = true;
    ++count_;
    ReleaseSRWLockExclusive(&lock_);
}

bool SceneBuffer::get(int latency, SceneSnapshot& out) {
    AcquireSRWLockShared(&lock_);
    bool ok = false;
    if (count_ > 0) {
        uint64_t back = static_cast<uint64_t>(latency < 0 ? 0 : latency);
        if (back >= count_) back = count_ - 1;
        if (back >= kRing) back = kRing - 1;
        out = ring_[(count_ - 1 - back) % kRing];
        ok = out.valid;
    }
    ReleaseSRWLockShared(&lock_);
    return ok;
}
