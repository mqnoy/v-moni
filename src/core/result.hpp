#pragma once

#include <optional>
#include <string>
#include <utility>

namespace vmoni {

template <typename T> class Result {
  public:
    static Result ok(T value) { return Result(std::move(value), std::nullopt); }
    static Result err(std::string error) { return Result(std::nullopt, std::move(error)); }

    [[nodiscard]] bool is_ok() const noexcept { return value_.has_value(); }
    [[nodiscard]] bool is_err() const noexcept { return error_.has_value(); }
    explicit operator bool() const noexcept { return is_ok(); }

    [[nodiscard]] const T &value() const { return *value_; }
    [[nodiscard]] T &value() { return *value_; }
    [[nodiscard]] const std::string &error() const { return *error_; }

  private:
    Result(std::optional<T> val, std::optional<std::string> err) : value_(std::move(val)), error_(std::move(err)) {}

    std::optional<T> value_;
    std::optional<std::string> error_;
};

template <> class Result<void> {
  public:
    static Result ok() { return Result(std::nullopt); }
    static Result err(std::string error) { return Result(std::move(error)); }

    [[nodiscard]] bool is_ok() const noexcept { return !error_.has_value(); }
    [[nodiscard]] bool is_err() const noexcept { return error_.has_value(); }
    explicit operator bool() const noexcept { return is_ok(); }

    [[nodiscard]] const std::string &error() const { return *error_; }

  private:
    explicit Result(std::optional<std::string> err) : error_(std::move(err)) {}
    std::optional<std::string> error_;
};

} // namespace vmoni
