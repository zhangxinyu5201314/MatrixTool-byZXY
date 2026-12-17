// 内置“天线算法”：实现 SDK 的 IValidator，仅产出线段图元。
// 未来插件化时，这个类就是与 DLL 插件对等的内置 Validator。
#pragma once

#include "matrix_tool_sdk.h"

class AntennaValidator final : public IValidator {
public:
    AntennaValidator();

    // 覆盖层配置变化时由宿主调用；颜色为 0..1 直通 alpha，线宽为像素。
    void setStyle(float r, float g, float b, float a, float thickness);

    bool getInfo(MtPluginInfo* info) const override;
    bool initialize(const MtHostServices* host, wchar_t* errorBuffer, uint32_t errorCapacityChars) override;
    void validate(const MtValidatorContext* context, const MtPrimitiveSink* sink) override;
    void shutdown() override;

private:
    float r_ = 1.0f;
    float g_ = 0.25f;
    float b_ = 0.25f;
    float a_ = 0.9f;
    float thickness_ = 2.0f;
    bool initialized_ = false;
};
