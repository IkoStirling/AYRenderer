#pragma once

#include "AYShader/ShaderResourcePool.h"

namespace ayt::render::detail {

// Compilation errors keep their existing reset/rebuild retry boundary. A full
// table of retained programs is temporary: retry once a pool safe point has
// actually made capacity available. No borrowed pool pointer is retained.
class ProgramAcquireFailure {
public:
    void reset() noexcept {
        _failure = shader::ShaderProgramAcquireFailure::None;
        _capacityRevision = 0;
    }
    void record(const shader::ShaderResourcePool& pool) {
        _failure = pool.lastProgramAcquireFailure();
        if (_failure == shader::ShaderProgramAcquireFailure::None)
            _failure = shader::ShaderProgramAcquireFailure::Other;
        _capacityRevision = pool.programCapacityRevision();
    }
    bool blocked(const shader::ShaderResourcePool& pool) const {
        return _failure == shader::ShaderProgramAcquireFailure::Other
            || (_failure == shader::ShaderProgramAcquireFailure::Capacity
                && _capacityRevision == pool.programCapacityRevision());
    }

private:
    shader::ShaderProgramAcquireFailure _failure = shader::ShaderProgramAcquireFailure::None;
    uint64_t _capacityRevision = 0;
};

} // namespace ayt::render::detail
