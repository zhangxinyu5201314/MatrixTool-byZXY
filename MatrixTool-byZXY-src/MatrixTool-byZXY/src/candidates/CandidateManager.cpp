#include "candidates/CandidateManager.h"

#include <algorithm>

CandidateManager::CandidateManager() = default;

void CandidateManager::clampActive() {
    if (items_.empty()) {
        active_ = 0;
        return;
    }
    if (active_ >= items_.size()) active_ = items_.size() - 1;
}

void CandidateManager::reset(const std::vector<std::pair<std::wstring, std::wstring>>& items, size_t activeIndex) {
    items_.clear();
    items_.reserve(items.size());
    for (const auto& kv : items) {
        Candidate c;
        c.spec = kv.first;
        c.source = kv.second;
        c.status = L"未附加（待解析）";
        items_.push_back(std::move(c));
    }
    locked_ = false;
    active_ = activeIndex;
    clampActive();
    groupCursor_.assign(groupCount(), 0);
    if (!items_.empty()) groupCursor_[activeGroup()] = activeInGroup();
}

void CandidateManager::clear() {
    items_.clear();
    groupCursor_.clear();
    active_ = 0;
    locked_ = false;
}

bool CandidateManager::moveWithinGroup(int delta) {
    if (locked_ || items_.empty() || delta == 0) return false;
    const size_t group = activeGroup();
    const size_t begin = group * kGroupSize;
    const size_t count = std::min(kGroupSize, items_.size() - begin);
    if (count <= 1) return false;
    const int n = static_cast<int>(count);
    const int cur = static_cast<int>(active_ - begin);
    int d = delta % n;
    const int next = ((cur + d) % n + n) % n;
    const size_t newActive = begin + static_cast<size_t>(next);
    if (newActive == active_) return false;
    active_ = newActive;
    groupCursor_[group] = static_cast<size_t>(next);
    return true;
}

bool CandidateManager::moveGroup(int delta) {
    if (locked_ || items_.empty() || delta == 0) return false;
    const size_t groups = groupCount();
    if (groups <= 1) return false;
    const int g = static_cast<int>(groups);
    const int curGroup = static_cast<int>(activeGroup());
    int d = delta % g;
    const int newGroup = ((curGroup + d) % g + g) % g;
    const size_t begin = static_cast<size_t>(newGroup) * kGroupSize;
    const size_t count = std::min(kGroupSize, items_.size() - begin);
    const size_t offset = std::min(groupCursor_[static_cast<size_t>(newGroup)], count - 1);
    const size_t newActive = begin + offset;
    if (newActive == active_) return false;
    active_ = newActive;
    return true;
}

bool CandidateManager::jumpTo(size_t index) {
    if (locked_ || index >= items_.size()) return false;
    if (index == active_) return false;
    active_ = index;
    groupCursor_[activeGroup()] = activeInGroup();
    return true;
}

std::vector<std::wstring> CandidateManager::specs() const {
    std::vector<std::wstring> out;
    out.reserve(items_.size());
    for (const Candidate& c : items_) out.push_back(c.spec);
    return out;
}

void CandidateManager::resetResolution(const std::wstring& status) {
    for (Candidate& c : items_) {
        c.resolved = 0;
        c.resolvedOk = false;
        c.status = status;
    }
}
