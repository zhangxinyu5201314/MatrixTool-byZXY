// 采集接口预留位：Windows.Graphics.Capture 优先，BitBlt 回退。
// 需求明确本轮不采集、不显示游戏画面，因此这里只有接口与占位实现，没有任何实际抓屏代码。
#pragma once

#include "common/WinCommon.h"

#include <cstdint>
#include <string>
#include <vector>

namespace capture {

enum class Method { WindowsGraphicsCapture, BitBlt };

inline Method MethodFromConfig(const std::wstring& value) {
    return (value == L"bitblt" || value == L"BitBlt" || value == L"BITBLT") ? Method::BitBlt
                                                                           : Method::WindowsGraphicsCapture;
}

inline const wchar_t* ConfigValue(Method method) {
    return method == Method::BitBlt ? L"bitblt" : L"wgc";
}

inline const wchar_t* DisplayName(Method method) {
    return method == Method::BitBlt ? L"BitBlt（回退，预留未实现）"
                                    : L"Windows.Graphics.Capture（优先，预留未实现）";
}

struct Frame {
    int width = 0;
    int height = 0;
    uint64_t timestampMs = 0;
    std::vector<uint8_t> bgra; // 预留：预乘 BGRA，自上而下
};

// 未来每个采集后端实现该接口。本轮没有派生类。
class ICaptureBackend {
public:
    virtual ~ICaptureBackend() = default;
    virtual Method method() const = 0;
    virtual const wchar_t* name() const = 0;
    virtual bool start(HWND targetWindow, std::wstring& error) = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;
    virtual bool grab(Frame& frame, std::wstring& error) = 0;
};

// 采集服务占位：按“WGC 优先、BitBlt 回退”的顺序描述能力，但本轮 start 必定失败并说明原因。
// 主程序当前不会调用 start()，也不把任何帧送入渲染器。
class CaptureService {
public:
    explicit CaptureService(Method preferred) : preferred_(preferred) {}
    ~CaptureService() { stop(); }

    Method preferredMethod() const { return preferred_; }
    Method activeMethod() const { return running_ ? active_ : preferred_; }
    bool isRunning() const { return running_; }
    const wchar_t* fallbackHint() const {
        return preferred_ == Method::WindowsGraphicsCapture ? L"Windows.Graphics.Capture 优先，BitBlt 回退"
                                                             : L"BitBlt 优先（配置为回退方式）";
    }

    bool start(HWND /*targetWindow*/, std::wstring& error) {
        error = L"采集接口为预留位，本轮未实现抓屏（当前策略：";
        error += fallbackHint();
        error += L"）";
        running_ = false;
        active_ = Method::BitBlt; // 仅为占位语义：WGC 未实现时本应回退，但当前也不尝试
        return false;
    }
    void stop() {
        running_ = false;
        active_ = preferred_;
    }

private:
    Method preferred_ = Method::WindowsGraphicsCapture;
    Method active_ = Method::WindowsGraphicsCapture;
    bool running_ = false;
};

} // namespace capture
