// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstdlib>
#include <memory>
#include "common/ab_switch.h"

namespace AbSwitch {

namespace detail {
std::atomic<int> side_now{-1};
}

namespace {

std::string Trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.remove_suffix(1);
    }
    return std::string{s};
}

bool IsLive(std::string_view name) {
    return std::find(std::begin(kLiveSwitches), std::end(kLiveSwitches), name) !=
           std::end(kLiveSwitches);
}

struct Running {
    Spec spec;
    std::unique_ptr<Sides> sides;
};

Running& Get() {
    static Running running = [] {
        Running r;
        const char* value = std::getenv("NHLPORT_AB");
        r.spec = ParseSpec(value ? value : "");
        if (r.spec.valid) {
            r.sides = std::make_unique<Sides>(r.spec);
            detail::side_now.store(0, std::memory_order_relaxed);
        }
        return r;
    }();
    return running;
}

} // namespace

Spec ParseSpec(std::string_view value) {
    Spec spec;
    std::string_view list = value;
    if (const auto colon = value.rfind(':'); colon != std::string_view::npos) {
        list = value.substr(0, colon);
        const std::string when = Trim(value.substr(colon + 1));
        if (when == "play") {
            spec.per_return = true;
        } else if (!when.empty()) {
            char* end = nullptr;
            const double seconds = std::strtod(when.c_str(), &end);
            if (end == when.c_str() || *end != '\0' || !(seconds >= 1.0) || seconds > 3600.0) {
                return spec; // malformed: no test
            }
            spec.period_s = seconds;
        }
    }
    size_t start = 0;
    while (start <= list.size()) {
        const size_t comma = list.find(',', start);
        const auto part = list.substr(start, comma == std::string_view::npos ? std::string_view::npos
                                                                             : comma - start);
        const std::string name = Trim(part);
        if (!name.empty()) {
            auto& target = IsLive(name) ? spec.names : spec.rejected;
            if (std::find(target.begin(), target.end(), name) == target.end()) {
                target.push_back(name);
            }
        }
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    spec.valid = !spec.names.empty();
    return spec;
}

void Sides::Tick(double now_s) noexcept {
    if (per_return || now_s < 0) {
        return;
    }
    const auto segment = static_cast<unsigned long long>(now_s / period_s);
    side.store(static_cast<int>(segment & 1), std::memory_order_relaxed);
}

void Sides::OnFlipRate(int rate) noexcept {
    const int previous = last_rate.exchange(rate, std::memory_order_relaxed);
    if (!per_return || rate != 0 || previous <= 0) {
        return;
    }
    const unsigned n = returns.fetch_add(1, std::memory_order_relaxed) + 1;
    side.store(static_cast<int>(n & 1), std::memory_order_relaxed);
}

int Slot(std::string_view name) {
    const auto& names = Get().spec.names;
    const auto it = std::find(names.begin(), names.end(), name);
    return it == names.end() ? -1 : static_cast<int>(it - names.begin());
}

int CurrentSide() {
    return detail::side_now.load(std::memory_order_relaxed);
}

void Tick(double now_s) {
    auto& r = Get();
    if (r.sides) {
        r.sides->Tick(now_s);
        detail::side_now.store(r.sides->Side(), std::memory_order_relaxed);
    }
}

void OnFlipRate(int rate) {
    auto& r = Get();
    if (r.sides) {
        r.sides->OnFlipRate(rate);
        detail::side_now.store(r.sides->Side(), std::memory_order_relaxed);
    }
}

const Spec& ActiveSpec() {
    return Get().spec;
}

} // namespace AbSwitch
