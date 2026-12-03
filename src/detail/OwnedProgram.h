#pragma once

#include "AYShader/ShaderProgramOwner.h"
#include "AYShader/ShaderResourcePool.h"
#include <utility>

namespace ayt::render::detail {

// Acquire and keep the result held until it reaches persistent storage. The
// last existing owner can be returned by a worker between a cache hit and the
// weak promotion. Reclaim that expired identity and repeat the actual request
// once; empty tokens from compilation/capacity failures are never retried here.
// The factory must acquire a fresh result from this pool, not return a saved
// borrowed token. This is a bounded recovery, not a new concurrent pool API.
template<class Factory>
shader::ShaderProgramOwner acquireProgramOwner(shader::ShaderResourcePool& pool,
                                               Factory&& factory) {
    const auto borrowed = factory();
    auto owner = pool.retainProgram(borrowed);
    if (owner.isValid() || borrowed.id() == 0) return owner;
    pool.collectReleasedPrograms();
    return pool.retainProgram(factory());
}

// Persistent pass storage. The base is only the borrowed submission token used
// by existing synchronous binding helpers; acquiring storage always requires a
// pool owner. This internal adapter has no device or pool pointer of its own.
class OwnedProgram final : public shader::ShaderResource {
public:
    OwnedProgram() noexcept = default;
    explicit OwnedProgram(shader::ShaderProgramOwner owner) noexcept
        : shader::ShaderResource(owner.resource()), _owner(std::move(owner)) {}
    OwnedProgram(const OwnedProgram&) noexcept = default;
    OwnedProgram& operator=(const OwnedProgram&) noexcept = default;
    OwnedProgram(OwnedProgram&& other) noexcept : _owner(std::move(other._owner)) {
        shader::ShaderResource::operator=(_owner.resource());
        other.shader::ShaderResource::reset();
    }
    OwnedProgram& operator=(OwnedProgram&& other) noexcept {
        if (this != &other) {
            _owner = std::move(other._owner);
            shader::ShaderResource::operator=(_owner.resource());
            other.shader::ShaderResource::reset();
        }
        return *this;
    }
    OwnedProgram& operator=(shader::ShaderProgramOwner owner) noexcept {
        _owner = std::move(owner);
        shader::ShaderResource::operator=(_owner.resource());
        return *this;
    }
    OwnedProgram& operator=(shader::ShaderResource) = delete;
    void reset() noexcept {
        shader::ShaderResource::reset();
        _owner.reset();
    }

private:
    shader::ShaderProgramOwner _owner;
};

} // namespace ayt::render::detail
