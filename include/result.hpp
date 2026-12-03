// result.hpp -- 统一错误返回类型（C++26 基线）
//
// 全项目“可能失败”的函数只走这一条通道：
//   无返回值的用 Status，有返回值的用 Result<T>；一律 [[nodiscard]]，
//   调用方不处理就无法编译（clang 只告警，GCC 会报 -Wunused-result）。
#pragma once

#include <version>

#if !defined(__cpp_lib_expected) || __cpp_lib_expected < 202202L
#  error "需要 <expected>（libstdc++ 13+）；本项目基线为 Debian 14 / GCC 16.2+ / libstdc++ 16"
#endif
#if !defined(__cpp_lib_print) || __cpp_lib_print < 202207L
#  error "需要 <print>（libstdc++ 14+）；本项目基线为 Debian 14 / GCC 16.2+ / libstdc++ 16"
#endif
#if !defined(__cpp_lib_jthread) || __cpp_lib_jthread < 201911L
#  error "需要 <stop_token>/<jthread>（libstdc++ 10+）；本项目基线为 Debian 14 / GCC 16.2+ / libstdc++ 16"
#endif

#include <expected>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace mc263 {

// 无返回值：Status 成功时是 void，失败时带一条面向用户的中文消息
using Status = std::expected<void, std::string>;
// 有返回值：Result<T> 成功时是 T，失败时同样是消息
template <class T>
using Result = std::expected<T, std::string>;

[[nodiscard]] inline std::unexpected<std::string> fail(std::string msg) {
    return std::unexpected(std::move(msg));
}

// 统一 "中文动作 + 路径 + 系统错误" 的拼法，避免每处手写 ": " 和 ec.message()
inline std::string ioError(std::string_view what, const std::error_code& ec) {
    return std::string(what) + ": " + ec.message();
}

} // namespace mc263
