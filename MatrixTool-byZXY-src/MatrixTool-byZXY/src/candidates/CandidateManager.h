// 候选矩阵集合与切换逻辑（每 10 个一组；组内/组间循环；支持锁定）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

class CandidateManager {
public:
    static constexpr size_t kGroupSize = 10;

    struct Candidate {
        std::wstring spec;          // 原始地址表达式（绝对十六进制或 模块名+偏移）
        std::wstring source;        // 来源文件名或 "手动添加" / "配置"
        uint64_t resolved = 0;      // 附加后解析出的绝对地址
        bool resolvedOk = false;
        std::wstring status;        // 解析状态或错误信息
    };

    CandidateManager();

    // 用给定列表重置（解除锁定，清空各组的记忆位置）；activeIndex 越界时夹紧。
    void reset(const std::vector<std::pair<std::wstring, std::wstring>>& items, size_t activeIndex);
    void clear();

    const std::vector<Candidate>& items() const { return items_; }
    std::vector<Candidate>& itemsMutable() { return items_; }

    size_t count() const { return items_.size(); }
    size_t groupCount() const { return (items_.size() + kGroupSize - 1) / kGroupSize; }
    size_t activeIndex() const { return active_; }
    size_t activeGroup() const { return items_.empty() ? 0 : active_ / kGroupSize; }
    size_t activeInGroup() const { return items_.empty() ? 0 : active_ % kGroupSize; }
    bool hasCurrent() const { return !items_.empty() && active_ < items_.size(); }
    const Candidate* current() const { return hasCurrent() ? &items_[active_] : nullptr; }

    bool locked() const { return locked_; }
    void setLocked(bool locked) { locked_ = locked; }
    bool toggleLock() { locked_ = !locked_; return locked_; }

    // 所有切换在锁定状态下都返回 false 且不改变 active_。
    // 返回 true 表示 active_ 确实发生了变化。
    bool moveWithinGroup(int delta); // delta = -1（上一个）/ +1（下一个）；在当前组内循环
    bool moveGroup(int delta);       // delta = -1（上一组）/ +1（下一组）；组间循环，恢复该组记忆位置
    bool jumpTo(size_t index);       // 直接切换（列表双击/按钮）

    std::vector<std::wstring> specs() const;

    // 重置所有候选的解析状态（断开连接或列表变更后调用）。
    void resetResolution(const std::wstring& status);

private:
    void clampActive();

    std::vector<Candidate> items_;
    size_t active_ = 0;
    std::vector<size_t> groupCursor_; // 每组上次停留的组内下标（0..9）
    bool locked_ = false;
};
