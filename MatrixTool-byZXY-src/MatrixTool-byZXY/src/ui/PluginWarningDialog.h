// =============================================================================
//  PluginWarningDialog  --  非官方插件风险确认框（模态，程序化 Win32 窗口）
// -----------------------------------------------------------------------------
//  每次启动对每个“未签名 / 验签失败”的 DLL 弹出一次（不记忆用户选择，下次启动仍会弹）。
//  正文文案固定：
//      ⚠️ 安全警告：正在加载非官方插件。
//      非官方插件可能存在安全风险，且可能因程序运行需求被提权。
//      请谨慎评估风险！
//  按钮：[拒绝加载]（普通按钮，默认/焦点，Enter/Esc 均视为拒绝）  [继续加载]（红色文字，owner-draw 按钮，背景默认）
//  文件名显示在窗口标题：“安全警告 - 非官方插件：<file>.dll”。
// =============================================================================
#pragma once

#include <string>

namespace pluginui {

// 返回 true = 继续加载（风险自担）；false = 拒绝加载。
bool ConfirmUnofficialPlugin(void* ownerHwnd, const std::wstring& dllFileName, const std::wstring& dllPath,
                             const std::wstring& signatureDetail);

} // namespace pluginui
