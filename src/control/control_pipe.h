#pragma once

#include "core/config.h"

namespace bf1vr {

class ControlPipe {
public:
    static ControlPipe& Instance();

    void Start(const Config& cfg);
    void Stop();

private:
    ControlPipe() = default;
    ~ControlPipe() = default;
    ControlPipe(const ControlPipe&) = delete;
    ControlPipe& operator=(const ControlPipe&) = delete;
};

} // namespace bf1vr
