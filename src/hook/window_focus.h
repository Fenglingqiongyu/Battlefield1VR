#pragma once

#include <Windows.h>
#include <cstdint>

namespace bf1vr {

class WindowFocus {
public:
    static WindowFocus& Instance();

    void Attach(HWND hwnd);
    void Detach();

    bool IsAttached() const;
    bool IsCloaked() const;
    uint64_t GetSuppressedCount() const;

private:
    WindowFocus() = default;
    ~WindowFocus() = default;
    WindowFocus(const WindowFocus&) = delete;
    WindowFocus& operator=(const WindowFocus&) = delete;
};

} // namespace bf1vr
