#pragma once
// ---------------------------------------------------------------------------
// Amethyst iOS —— std::format 兼容层（由 Natives/patch_sfpew_ios.py 生成）
//
// 背景：libc++ 的 std::format 在模板展开时**无条件**实例化
// __format/formatter_floating_point.h，后者调用 std::to_chars(float) /
// std::to_chars(double)。这两个重载在 iPhoneOS SDK 里标了
// availability(introduced=iOS 16.3)，而本工程 deployment target = 14.0，于是
// AppleClang 直接报 hard error：
//     error: 'to_chars' is unavailable: introduced in iOS 16.3
// 实测即便实参全是整数/字符串（std::format<unsigned, string, string>）也照样
// 触发 —— 所以改掉浮点格式说明符、或 -Wno-unguarded-availability{,-new}
// 都压不住（后者只管 warn 级，这条是 err 级）。
//
// 对策：本工程用到的占位符子集极小（实测全树只有 {}、{0}、{1}、{2}、{:x}、
// {:.1f}），这里给出不依赖 <format> / to_chars 的最小实现，把 std::format
// 整体替换掉。保持 deployment target 14.0，iOS 14~16.2 不会有任何弱引用可踩。
//
// 每个实参单独开一个 ostringstream 并只在其上设格式旗标，因此旗标不会串到
// 后续实参上。
// ---------------------------------------------------------------------------
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>

namespace fpefmt {
namespace detail {

inline void apply_spec(std::ostringstream& os, const std::string& spec) {
    if (spec.empty()) return;
    const std::size_t dot = spec.find('.');
    if (dot != std::string::npos) {
        std::size_t p = 0;
        for (std::size_t k = dot + 1; k < spec.size() && spec[k] >= '0' && spec[k] <= '9'; ++k)
            p = p * 10u + static_cast<std::size_t>(spec[k] - '0');
        os << std::setprecision(static_cast<std::streamsize>(p));
        if (spec.find_first_of("fF") != std::string::npos)
            os << std::fixed;
        else if (spec.find_first_of("eE") != std::string::npos)
            os << std::scientific;
    }
    if (spec.find_first_of("xX") != std::string::npos) {
        os << std::hex;
        if (spec.find('X') != std::string::npos) os << std::uppercase;
    }
}

template <typename T>
inline void put(std::ostringstream& os, const T& v, const std::string& spec) {
    std::ostringstream one;
    apply_spec(one, spec);
    using U = typename std::decay<T>::type;
    if constexpr (std::is_same<U, bool>::value)
        one << (v ? "true" : "false");
    else
        one << v;
    os << one.str();
}

template <std::size_t I, typename Tuple>
inline void emit_at(std::size_t n, std::ostringstream& os, const std::string& spec, const Tuple& t) {
    if constexpr (I < std::tuple_size<Tuple>::value) {
        if (n == I) {
            put(os, std::get<I>(t), spec);
            return;
        }
        emit_at<I + 1>(n, os, spec, t);
    } else {
        // 实参不足（上游改了格式串）—— 保留占位符而不是越界
        os << "{}";
    }
}

}  // namespace detail

template <typename... Ts>
inline std::string format(const std::string& fmt, Ts&&... args) {
    auto t = std::forward_as_tuple(std::forward<Ts>(args)...);
    std::ostringstream os;
    std::size_t i = 0;
    std::size_t n = 0;
    while (i < fmt.size()) {
        const char c = fmt[i];
        if (c == '{') {
            if (i + 1 < fmt.size() && fmt[i + 1] == '{') {
                os << '{';
                i += 2;
                continue;
            }
            const std::size_t close = fmt.find('}', i);
            if (close == std::string::npos) {
                os << c;
                ++i;
                continue;
            }
            const std::string body = fmt.substr(i + 1, close - i - 1);
            const std::size_t colon = body.find(':');
            const std::string idx_s = (colon == std::string::npos) ? body : body.substr(0, colon);
            const std::string spec = (colon == std::string::npos) ? std::string() : body.substr(colon + 1);
            std::size_t idx = n;
            if (idx_s.empty()) {
                ++n;  // 自动编号
            } else {
                const char* s = idx_s.c_str();
                char* endp = nullptr;
                const unsigned long v = std::strtoul(s, &endp, 10);
                if (endp != nullptr && *endp == '\0') idx = static_cast<std::size_t>(v);
            }
            detail::emit_at<0>(idx, os, spec, t);
            i = close + 1;
            continue;
        }
        if (c == '}' && i + 1 < fmt.size() && fmt[i + 1] == '}') {
            os << '}';
            i += 2;
            continue;
        }
        os << c;
        ++i;
    }
    return os.str();
}

}  // namespace fpefmt
