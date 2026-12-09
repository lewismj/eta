#pragma once

#include <functional>
#include <expected>
#include <initializer_list>
#include <memory>
#include <type_traits>
#include <span>
#include <string>
#include <vector>
#include <eta/runtime/nanbox.h>
#include <eta/runtime/error.h>

namespace eta::runtime::types {
    using namespace eta::runtime::nanbox;
    using namespace eta::runtime::error;

    /**
     * @brief Lightweight primitive-argument view.
     *
     * Supports zero-copy calls from VM stack spans while preserving existing
     * call sites that pass vectors or brace-initializer arguments.
     */
    class PrimitiveArgs {
    public:
        PrimitiveArgs(std::span<const LispVal> view) : view_(view) {}
        PrimitiveArgs(const std::vector<LispVal>& vec) : view_(vec) {}
        PrimitiveArgs(std::initializer_list<LispVal> init) : owned_(init), view_(owned_) {}
        PrimitiveArgs(std::vector<LispVal>&&) = delete;

        [[nodiscard]] std::size_t size() const noexcept { return view_.size(); }
        [[nodiscard]] bool empty() const noexcept { return view_.empty(); }
        [[nodiscard]] const LispVal* data() const noexcept { return view_.data(); }
        [[nodiscard]] const LispVal& operator[](std::size_t idx) const noexcept { return view_[idx]; }
        [[nodiscard]] auto begin() const noexcept { return view_.begin(); }
        [[nodiscard]] auto end() const noexcept { return view_.end(); }
        [[nodiscard]] operator std::span<const LispVal>() const noexcept { return view_; }

    private:
        std::vector<LispVal> owned_{};
        std::span<const LispVal> view_{};
    };

    using PrimitiveFunc = std::function<std::expected<LispVal, RuntimeError>(PrimitiveArgs)>;

    /**
     * A primitive's function, shared and immutable. A builtin is installed
     * as a Primitive object in every heap (each actor has its own): sharing
     * makes each install a reference count, not a copy of the function and
     * its captures. Assigning a new function replaces the reference, so
     * primitives already installed keep the one they were given.
     */
    class SharedPrimitiveFunc {
    public:
        SharedPrimitiveFunc() = default;
        SharedPrimitiveFunc(std::nullptr_t) noexcept {}
        SharedPrimitiveFunc(PrimitiveFunc func)
            : ptr_(func ? std::make_shared<const PrimitiveFunc>(std::move(func)) : nullptr) {}
        SharedPrimitiveFunc(std::shared_ptr<const PrimitiveFunc> ptr) noexcept
            : ptr_(std::move(ptr)) {}

        /// Any other callable: wrapped once, as PrimitiveFunc would be.
        template<typename F>
        requires (!std::is_same_v<std::remove_cvref_t<F>, SharedPrimitiveFunc>
                  && !std::is_same_v<std::remove_cvref_t<F>, PrimitiveFunc>
                  && !std::is_same_v<std::remove_cvref_t<F>, std::nullptr_t>
                  && !std::is_same_v<std::remove_cvref_t<F>, std::shared_ptr<const PrimitiveFunc>>
                  && std::is_constructible_v<PrimitiveFunc, F&&>)
        SharedPrimitiveFunc(F&& func)
            : SharedPrimitiveFunc(PrimitiveFunc(std::forward<F>(func))) {}

        std::expected<LispVal, RuntimeError> operator()(PrimitiveArgs args) const {
            return (*ptr_)(args);
        }

        [[nodiscard]] explicit operator bool() const noexcept { return ptr_ && *ptr_; }

        /// The underlying function (empty if none).
        [[nodiscard]] const PrimitiveFunc& get() const noexcept {
            static const PrimitiveFunc empty{};
            return ptr_ ? *ptr_ : empty;
        }

        [[nodiscard]] const std::shared_ptr<const PrimitiveFunc>& shared() const noexcept {
            return ptr_;
        }

    private:
        std::shared_ptr<const PrimitiveFunc> ptr_{};
    };

    struct Primitive {
        SharedPrimitiveFunc func {};
        uint32_t arity {};
        bool has_rest {};
        std::string debug_name {};          ///< Optional profiler/debug label
        bool is_blocking {};                ///< Cached builtin_is_blocking(debug_name); set at install
        std::vector<LispVal> gc_roots {};  ///< LispVals captured by func that GC must trace
    };

}
