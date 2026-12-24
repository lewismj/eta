#pragma once

/**
 * @file torch_primitives.h
 * @brief Register libtorch tensor/autograd/nn/optim primitives into an Eta BuiltinEnvironment.
 *
 * All primitives capture Heap& by reference for allocation.
 */

#include "eta/runtime/primitive_runtime.h"
#include <cmath>
#include <mutex>
#include <optional>
#include <utility>
#include <sstream>
#include <string>
#include <vector>

#include <torch/torch.h>
#include <ATen/ScalarOps.h>

#include <eta/runtime/builtin_env.h>
#include <eta/runtime/memory/heap.h>
#include <eta/runtime/memory/intern_table.h>
#include <eta/runtime/nanbox.h>
#include <eta/runtime/error.h>
#include <eta/runtime/numeric_value.h>
#include <eta/runtime/random_engines.h>
#include <eta/runtime/vm/vm.h>

#include "tensor_ptr.h"
#include "nn_module_ptr.h"
#include "optimizer_ptr.h"
#include "torch_factory.h"

namespace eta::torch_bindings {

using namespace eta::runtime;
using namespace eta::runtime::nanbox;
using namespace eta::runtime::memory::heap;
using namespace eta::runtime::memory::intern;
using namespace eta::runtime::error;
using Args = std::span<const LispVal>;

/// Helpers

inline TensorPtr* get_tensor(Heap& heap, LispVal v) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return nullptr;
    return heap.try_get_as<ObjectKind::Tensor, TensorPtr>(ops::payload(v));
}

inline types::FactTable* get_fact_table(Heap& heap, LispVal v) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return nullptr;
    return heap.try_get_as<ObjectKind::FactTable, types::FactTable>(ops::payload(v));
}

inline NNModulePtr* get_nn_module(Heap& heap, LispVal v) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return nullptr;
    return heap.try_get_as<ObjectKind::NNModule, NNModulePtr>(ops::payload(v));
}

inline OptimizerPtr* get_optimizer(Heap& heap, LispVal v) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return nullptr;
    return heap.try_get_as<ObjectKind::Optimizer, OptimizerPtr>(ops::payload(v));
}

/// Extract a double from a LispVal (fixnum or flonum).
inline std::optional<double> to_double(LispVal v, Heap& heap) {
    auto n = classify_numeric(v, heap);
    if (n.is_fixnum()) return static_cast<double>(n.int_val);
    if (n.is_flonum()) return n.float_val;
    return std::nullopt;
}

/// Extract an int64 from a LispVal fixnum.
inline std::optional<int64_t> to_int64(LispVal v, Heap& heap) {
    auto n = classify_numeric(v, heap);
    if (n.is_fixnum()) return n.int_val;
    if (n.is_flonum() && n.float_val == std::floor(n.float_val))
        return static_cast<int64_t>(n.float_val);
    return std::nullopt;
}

/// A number as a libtorch Scalar: a fixnum stays an integer, a flonum a double.
inline std::optional<::torch::Scalar> to_scalar(LispVal v, Heap& heap) {
    auto n = classify_numeric(v, heap);
    if (n.is_fixnum()) return ::torch::Scalar(static_cast<int64_t>(n.int_val));
    if (n.is_flonum()) return ::torch::Scalar(n.float_val);
    return std::nullopt;
}

/// Build a shape vector from an Eta list of fixnums.
inline std::vector<int64_t> list_to_shape(LispVal v, Heap& heap) {
    std::vector<int64_t> shape;
    while (v != Nil) {
        if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) break;
        auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(v));
        if (!cons) break;
        auto dim = to_int64(cons->car, heap);
        if (dim) shape.push_back(*dim);
        v = cons->cdr;
    }
    return shape;
}

inline RuntimeError torch_error(const std::string& msg) {
    return RuntimeError{VMError{RuntimeErrorCode::TypeError, msg}};
}

/// Dtypes

/// Eta's name for each dtype, as a symbol: (zeros '(2 2) 'int64).
struct DtypeName {
    const char* name;
    ::torch::ScalarType type;
};

inline constexpr DtypeName dtype_names[] = {
    {"float32",  ::torch::kFloat},
    {"float64",  ::torch::kDouble},
    {"float16",  ::torch::kHalf},
    {"bfloat16", ::torch::kBFloat16},
    {"int64",    ::torch::kLong},
    {"int32",    ::torch::kInt},
    {"int16",    ::torch::kShort},
    {"int8",     ::torch::kChar},
    {"uint8",    ::torch::kByte},
    {"bool",     ::torch::kBool},
};

inline std::string dtype_list() {
    std::string out;
    for (const auto& d : dtype_names) {
        if (!out.empty()) out += ", ";
        out += d.name;
    }
    return out;
}

inline std::optional<::torch::ScalarType> dtype_from_symbol(LispVal v, InternTable& intern) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::Symbol) return std::nullopt;
    auto sv = intern.get_string(ops::payload(v));
    if (!sv) return std::nullopt;
    for (const auto& d : dtype_names)
        if (*sv == d.name) return d.type;
    return std::nullopt;
}

inline std::expected<LispVal, RuntimeError> dtype_symbol(::torch::ScalarType type, InternTable& intern) {
    for (const auto& d : dtype_names)
        if (d.type == type) return memory::factory::make_symbol(intern, d.name);
    return memory::factory::make_symbol(intern, std::string(c10::toString(type)));
}

/// The dtype argument at @p index, or the default floating dtype when it is absent.
inline std::expected<::torch::ScalarType, RuntimeError>
optional_dtype(const std::string& who, Args args, std::size_t index, InternTable& intern) {
    if (args.size() > index + 1)
        return std::unexpected(torch_error(who + ": too many arguments"));
    if (args.size() <= index) return c10::get_default_dtype_as_scalartype();
    auto dtype = dtype_from_symbol(args[index], intern);
    if (!dtype) return std::unexpected(torch_error(who + ": unknown dtype; expected one of " + dtype_list()));
    return *dtype;
}

/**
 * Tensors start in float64, Eta's number type, not libtorch's float32.
 * The default is process-wide: set-default-dtype! changes it for every actor.
 */
inline void use_float64_by_default() {
    static std::once_flag once;
    std::call_once(once, [] { c10::set_default_dtype(c10::scalarTypeToTypeMeta(::torch::kDouble)); });
}

/// Conversions

/**
 * A flat Eta list of numbers (or booleans, as 1 and 0) as a 1-D tensor of
 * @p dtype, or of the default dtype.
 */
inline std::expected<::torch::Tensor, RuntimeError>
list_to_tensor(LispVal v, Heap& heap, std::optional<::torch::ScalarType> dtype = std::nullopt) {
    std::vector<double> vals;
    while (v != Nil) {
        if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject)
            return std::unexpected(torch_error("expected a proper list of numbers"));
        auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(v));
        if (!cons) return std::unexpected(torch_error("expected a proper list of numbers"));
        if (cons->car == True || cons->car == False) {
            vals.push_back(cons->car == True ? 1.0 : 0.0);
        } else {
            auto d = to_double(cons->car, heap);
            if (!d) return std::unexpected(torch_error("expected a list of numbers or booleans"));
            vals.push_back(*d);
        }
        v = cons->cdr;
    }
    return ::torch::tensor(vals, ::torch::kFloat64)
        .to(dtype.value_or(c10::get_default_dtype_as_scalartype()));
}

/**
 * Every element of @p t, in order, as Eta values: fixnums for integer
 * tensors, booleans for bool tensors, flonums for floating tensors.
 */
inline std::expected<std::vector<LispVal>, RuntimeError> tensor_values(const ::torch::Tensor& t) {
    auto flat = t.detach().flatten().cpu().contiguous();
    const auto n = flat.numel();
    std::vector<LispVal> out;
    out.reserve(static_cast<std::size_t>(n));
    const auto type = flat.scalar_type();
    if (type == ::torch::kBool) {
        const auto* p = flat.data_ptr<bool>();
        for (int64_t i = 0; i < n; ++i) out.push_back(p[i] ? True : False);
    } else if (c10::isIntegralType(type, /*includeBool=*/false)) {
        auto longs = flat.to(::torch::kLong);
        const auto* p = longs.data_ptr<int64_t>();
        for (int64_t i = 0; i < n; ++i) {
            auto enc = ops::encode(p[i]);
            if (!enc) return std::unexpected(torch_error("integer element outside the fixnum range"));
            out.push_back(*enc);
        }
    } else if (c10::isFloatingType(type)) {
        auto doubles = flat.to(::torch::kDouble);
        const auto* p = doubles.data_ptr<double>();
        for (int64_t i = 0; i < n; ++i) out.push_back(*ops::encode(p[i]));
    } else {
        return std::unexpected(torch_error(std::string("tensors of dtype ") + c10::toString(type) + " are not supported"));
    }
    return out;
}

/// Flat tensor to Eta list.
inline std::expected<LispVal, RuntimeError> tensor_to_list(const ::torch::Tensor& t, Heap& heap) {
    auto values = tensor_values(t);
    if (!values) return std::unexpected(values.error());
    /// The list built so far is held only in `result` while the next cell allocates.
    auto roots = heap.make_external_root_frame();
    LispVal result = Nil;
    for (auto it = values->rbegin(); it != values->rend(); ++it) {
        auto cell = memory::factory::make_cons(heap, *it, result);
        if (!cell) return std::unexpected(cell.error());
        result = *cell;
        roots.push(result);
    }
    return result;
}

/**
 * An operand of an element-wise operator: a tensor, or a number, which takes
 * part as a wrapped scalar (as a Python number does in PyTorch). A number
 * does not change the tensor's dtype, except that an integer tensor with a
 * flonum gives the default floating dtype.
 */
inline std::optional<::torch::Tensor> tensor_operand(Heap& heap, LispVal v) {
    if (auto* t = get_tensor(heap, v)) return t->tensor;
    if (auto s = to_scalar(v, heap)) return at::native::wrapped_scalar_tensor(*s);
    return std::nullopt;
}

/// The two operands of a binary operator: tensors or numbers, at least one a tensor.
inline std::optional<std::pair<::torch::Tensor, ::torch::Tensor>>
tensor_operands(Heap& heap, LispVal a, LispVal b) {
    if (!get_tensor(heap, a) && !get_tensor(heap, b)) return std::nullopt;
    auto ta = tensor_operand(heap, a);
    auto tb = tensor_operand(heap, b);
    if (!ta || !tb) return std::nullopt;
    return std::pair{std::move(*ta), std::move(*tb)};
}

/// The tensors of a proper Eta list of tensors, in order.
inline std::expected<std::vector<::torch::Tensor>, RuntimeError>
tensor_list(Heap& heap, LispVal v, const std::string& who) {
    std::vector<::torch::Tensor> out;
    while (v != Nil) {
        auto* cons = ops::is_boxed(v) && ops::tag(v) == Tag::HeapObject
            ? heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(v)) : nullptr;
        auto* t = cons ? get_tensor(heap, cons->car) : nullptr;
        if (!t) return std::unexpected(torch_error(who + ": a list of tensors required"));
        out.push_back(t->tensor);
        v = cons->cdr;
    }
    return out;
}

/// A dimension or index argument: an integer.
inline std::expected<int64_t, RuntimeError> int_arg(Heap& heap, LispVal v, const std::string& who, const char* what) {
    if (auto n = to_int64(v, heap)) return *n;
    return std::unexpected(torch_error(who + ": " + what + " must be an integer"));
}

/// A tensor argument.
inline std::expected<::torch::Tensor, RuntimeError> tensor_arg(Heap& heap, LispVal v, const std::string& who, const char* what) {
    if (auto* t = get_tensor(heap, v)) return t->tensor;
    return std::unexpected(torch_error(who + ": " + what + " must be a tensor"));
}

/// Registration

inline void register_torch_primitives(BuiltinEnvironment& env, Heap& heap,
                                       [[maybe_unused]] InternTable& intern_table,
                                       [[maybe_unused]] vm::VM* vm = nullptr) {
    const auto rt = eta::runtime::PrimitiveRuntime::for_registration(heap, intern_table, vm);

    use_float64_by_default();

    /**
     * Every primitive is registered through `def`, which turns an exception
     * from libtorch (a shape mismatch, a dtype it does not support, a failed
     * file read) into a runtime error naming the primitive.
     */
    auto def = [&env](std::string name, uint32_t arity, bool has_rest, auto fn) {
        env.register_builtin(name, arity, has_rest,
            [name, fn = std::move(fn)](Args args) -> std::expected<LispVal, RuntimeError> {
                try {
                    return fn(args);
                } catch (const c10::Error& e) {
                    return std::unexpected(torch_error(name + ": " + e.what_without_backtrace()));
                } catch (const std::exception& e) {
                    return std::unexpected(torch_error(name + ": " + e.what()));
                }
            });
    };

    /// Tensor creation

    /**
     * (torch/tensor number-or-list option ...)
     *   Each option is a dtype symbol or #t (requires grad).
     */
    def("torch/tensor", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto dtype = c10::get_default_dtype_as_scalartype();
        bool requires_grad = false;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == True) { requires_grad = true; continue; }
            auto d = dtype_from_symbol(args[i], rt.intern_table());
            if (!d) return std::unexpected(torch_error("torch/tensor: options are a dtype (" + dtype_list() + ") or #t"));
            dtype = *d;
        }
        ::torch::Tensor t;
        if (auto s = to_scalar(args[0], heap)) {
            t = ::torch::scalar_tensor(*s, ::torch::TensorOptions().dtype(dtype));
        } else {
            auto list = list_to_tensor(args[0], heap, dtype);
            if (!list) return std::unexpected(torch_error("torch/tensor: a number or a list of numbers required"));
            t = std::move(*list);
        }
        if (requires_grad) t.set_requires_grad(true);
        return factory::make_tensor(heap, std::move(t));
    });

    /// (torch/ones shape-list [dtype])
    def("torch/ones", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto shape = list_to_shape(args[0], heap);
        if (shape.empty()) return std::unexpected(torch_error("torch/ones: invalid shape"));
        auto dtype = optional_dtype("torch/ones", args, 1, rt.intern_table());
        if (!dtype) return std::unexpected(dtype.error());
        return factory::make_tensor(heap, ::torch::ones(shape, *dtype));
    });

    /// (torch/zeros shape-list [dtype])
    def("torch/zeros", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto shape = list_to_shape(args[0], heap);
        if (shape.empty()) return std::unexpected(torch_error("torch/zeros: invalid shape"));
        auto dtype = optional_dtype("torch/zeros", args, 1, rt.intern_table());
        if (!dtype) return std::unexpected(dtype.error());
        return factory::make_tensor(heap, ::torch::zeros(shape, *dtype));
    });

    /// (torch/randn shape-list [dtype]), dtype floating
    def("torch/randn", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto shape = list_to_shape(args[0], heap);
        if (shape.empty()) return std::unexpected(torch_error("torch/randn: invalid shape"));
        auto dtype = optional_dtype("torch/randn", args, 1, rt.intern_table());
        if (!dtype) return std::unexpected(dtype.error());
        return factory::make_tensor(heap, ::torch::randn(shape, *dtype));
    });

    /// (torch/randperm n [dtype]): 0 .. n-1 in a random order, int64 unless dtype says otherwise
    def("torch/randperm", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto n = to_int64(args[0], heap);
        if (!n || *n < 0) return std::unexpected(torch_error("torch/randperm: a non-negative integer n required"));
        if (args.size() > 2) return std::unexpected(torch_error("torch/randperm: too many arguments"));
        auto dtype = ::torch::kLong;
        if (args.size() == 2) {
            auto d = dtype_from_symbol(args[1], rt.intern_table());
            if (!d) return std::unexpected(torch_error("torch/randperm: unknown dtype; expected one of " + dtype_list()));
            dtype = *d;
        }
        return factory::make_tensor(heap, ::torch::randperm(*n, ::torch::TensorOptions().dtype(dtype)));
    });

    /// (torch/manual-seed seed)
    def("torch/manual-seed", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto seed = to_int64(args[0], heap);
        if (!seed || *seed < 0)
            return std::unexpected(torch_error("torch/manual-seed: non-negative integer seed required"));
        ::torch::manual_seed(static_cast<uint64_t>(*seed));
        return args[0];
    });

    /// (torch/fill-uniform! t g [antithetic]) and (torch/fill-normal! t g [antithetic] [inverse | ziggurat]):
    /// the draws random:uniform-vector! or random:normal-vector! would give from a std.random
    /// generator, in element order, rounded to the tensor's dtype.
    const auto def_random_fill = [&def, rt](const char* name, bool normal) {
        def(name, 2, true, [rt, name, normal](Args args) -> std::expected<LispVal, RuntimeError> {
            auto& heap = rt.heap();
            const std::string who(name);
            auto* t = get_tensor(heap, args[0]);
            if (!t) return std::unexpected(torch_error(who + ": tensor required"));
            if (!t->tensor.is_floating_point()) {
                return std::unexpected(torch_error(who + ": the tensor must have a floating dtype"));
            }
            bool antithetic = false;
            auto method = random::NormalMethod::Inverse;
            for (std::size_t i = 2; i < args.size(); ++i) {
                std::string_view flag;
                if (ops::is_boxed(args[i]) && ops::tag(args[i]) == Tag::Symbol) {
                    if (auto name = rt.intern_table().get_string(ops::payload(args[i]))) flag = *name;
                }
                if (flag == "antithetic") antithetic = true;
                else if (normal && flag == "inverse") method = random::NormalMethod::Inverse;
                else if (normal && flag == "ziggurat") method = random::NormalMethod::Ziggurat;
                else return std::unexpected(torch_error(who + (normal
                    ? ": options are 'antithetic, 'inverse, 'ziggurat" : ": the option is 'antithetic")));
            }
            auto* g = ops::is_boxed(args[1]) && ops::tag(args[1]) == Tag::HeapObject
                ? heap.try_get_as<ObjectKind::ByteVector, types::ByteVector>(ops::payload(args[1])) : nullptr;
            if (!g || !random::kind_of(g->data)) {
                return std::unexpected(torch_error(who + ": not a random generator (see random:new)"));
            }
            std::vector<double> xs(static_cast<std::size_t>(t->tensor.numel()));
            auto filled = normal ? random::fill_normal(g->data, xs, method, antithetic)
                                 : random::fill_uniform(g->data, xs, antithetic);
            if (!filled) return std::unexpected(torch_error(who + ": " + filled.error()));
            ::torch::NoGradGuard no_grad;
            t->tensor.copy_(::torch::from_blob(xs.data(), t->tensor.sizes(), ::torch::kFloat64));
            return args[0];
        });
    };
    def_random_fill("torch/fill-uniform!", false);
    def_random_fill("torch/fill-normal!", true);

    /// (torch/arange start end step [dtype])
    def("torch/arange", 3, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto s = to_scalar(args[0], heap), e = to_scalar(args[1], heap), st = to_scalar(args[2], heap);
        if (!s || !e || !st) return std::unexpected(torch_error("torch/arange: numeric args required"));
        auto dtype = optional_dtype("torch/arange", args, 3, rt.intern_table());
        if (!dtype) return std::unexpected(dtype.error());
        return factory::make_tensor(heap, ::torch::arange(*s, *e, *st, *dtype));
    });

    /// (torch/linspace start end steps)
    def("torch/linspace", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto s = to_double(args[0], heap), e = to_double(args[1], heap);
        auto n = to_int64(args[2], heap);
        if (!s || !e || !n) return std::unexpected(torch_error("torch/linspace: numeric args required"));
        return factory::make_tensor(heap, ::torch::linspace(*s, *e, *n, c10::get_default_dtype_as_scalartype()));
    });

    /// (torch/from-list list [dtype])
    def("torch/from-list", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto dtype = optional_dtype("torch/from-list", args, 1, rt.intern_table());
        if (!dtype) return std::unexpected(dtype.error());
        auto t = list_to_tensor(args[0], heap, *dtype);
        if (!t) return std::unexpected(torch_error("torch/from-list: " + std::get<VMError>(t.error()).message));
        return factory::make_tensor(heap, std::move(*t));
    });

    /// Dtypes

    /// (torch/dtype t) -> symbol, e.g. float64
    def("torch/dtype", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto* t = get_tensor(rt.heap(), args[0]);
        if (!t) return std::unexpected(torch_error("torch/dtype: tensor required"));
        return dtype_symbol(t->tensor.scalar_type(), rt.intern_table());
    });

    /// (torch/to-dtype t dtype) -> a copy in dtype (t itself if it is already)
    def("torch/to-dtype", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/to-dtype: tensor required"));
        auto dtype = dtype_from_symbol(args[1], rt.intern_table());
        if (!dtype) return std::unexpected(torch_error("torch/to-dtype: unknown dtype; expected one of " + dtype_list()));
        return factory::make_tensor(heap, t->tensor.to(*dtype));
    });

    /// (torch/default-dtype) -> the dtype of new floating tensors and modules
    def("torch/default-dtype", 0, false, [rt](Args) -> std::expected<LispVal, RuntimeError> {
        return dtype_symbol(c10::get_default_dtype_as_scalartype(), rt.intern_table());
    });

    /// (torch/set-default-dtype! dtype), dtype float32 or float64; process-wide
    def("torch/set-default-dtype!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto dtype = dtype_from_symbol(args[0], rt.intern_table());
        if (!dtype || (*dtype != ::torch::kFloat && *dtype != ::torch::kDouble))
            return std::unexpected(torch_error("torch/set-default-dtype!: float32 or float64 required"));
        c10::set_default_dtype(c10::scalarTypeToTypeMeta(*dtype));
        return args[0];
    });

    /// Tensor predicates

    /// (torch/tensor? x)
    def("torch/tensor?", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        return get_tensor(heap, args[0]) ? True : False;
    });

    /// Arithmetic: either argument may be a number

    auto def_elementwise = [&def, rt](std::string name, auto op) {
        def(name, 2, false, [rt, name, op](Args args) -> std::expected<LispVal, RuntimeError> {
            auto& heap = rt.heap();
            auto operands = tensor_operands(heap, args[0], args[1]);
            if (!operands)
                return std::unexpected(torch_error(name + ": tensors or numbers required, at least one a tensor"));
            return factory::make_tensor(heap, op(operands->first, operands->second));
        });
    };
    using ::torch::Tensor;
    def_elementwise("torch/add", [](const Tensor& a, const Tensor& b) { return a + b; });
    def_elementwise("torch/sub", [](const Tensor& a, const Tensor& b) { return a - b; });
    def_elementwise("torch/mul", [](const Tensor& a, const Tensor& b) { return a * b; });
    def_elementwise("torch/div", [](const Tensor& a, const Tensor& b) { return a / b; });
    def_elementwise("torch/pow", [](const Tensor& a, const Tensor& b) { return ::torch::pow(a, b); });
    /// Python's %: the result takes the sign of the divisor.
    def_elementwise("torch/remainder", [](const Tensor& a, const Tensor& b) { return ::torch::remainder(a, b); });
    /// Python's //: rounds toward negative infinity.
    def_elementwise("torch/floor-divide", [](const Tensor& a, const Tensor& b) { return ::torch::floor_divide(a, b); });

    /// Comparisons: bool tensors
    def_elementwise("torch/eq", [](const Tensor& a, const Tensor& b) { return ::torch::eq(a, b); });
    def_elementwise("torch/lt", [](const Tensor& a, const Tensor& b) { return ::torch::lt(a, b); });
    def_elementwise("torch/le", [](const Tensor& a, const Tensor& b) { return ::torch::le(a, b); });
    def_elementwise("torch/gt", [](const Tensor& a, const Tensor& b) { return ::torch::gt(a, b); });
    def_elementwise("torch/ge", [](const Tensor& a, const Tensor& b) { return ::torch::ge(a, b); });

    /// Logical: any dtype, zero is false; bool tensors
    def_elementwise("torch/logical-and", [](const Tensor& a, const Tensor& b) { return ::torch::logical_and(a, b); });
    def_elementwise("torch/logical-or", [](const Tensor& a, const Tensor& b) { return ::torch::logical_or(a, b); });

    /// Bitwise: integer and bool tensors
    def_elementwise("torch/bit-and", [](const Tensor& a, const Tensor& b) { return ::torch::bitwise_and(a, b); });
    def_elementwise("torch/bit-or", [](const Tensor& a, const Tensor& b) { return ::torch::bitwise_or(a, b); });
    def_elementwise("torch/bit-xor", [](const Tensor& a, const Tensor& b) { return ::torch::bitwise_xor(a, b); });
    def_elementwise("torch/shift-left", [](const Tensor& a, const Tensor& b) { return ::torch::bitwise_left_shift(a, b); });
    def_elementwise("torch/shift-right", [](const Tensor& a, const Tensor& b) { return ::torch::bitwise_right_shift(a, b); });

    /// (torch/where condition a b): a where condition is true, else b; a and b tensors or numbers
    def("torch/where", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto* c = get_tensor(heap, args[0]);
        if (!c || c->tensor.scalar_type() != ::torch::kBool)
            return std::unexpected(torch_error("torch/where: the condition must be a bool tensor"));
        auto a = tensor_operand(heap, args[1]);
        auto b = tensor_operand(heap, args[2]);
        if (!a || !b) return std::unexpected(torch_error("torch/where: the values must be tensors or numbers"));
        return factory::make_tensor(heap, ::torch::where(c->tensor, *a, *b));
    });

    /**
     * (torch/clamp t min max): min and max are numbers, tensors or #f (no
     * bound on that side), at least one of them given.
     */
    def("torch/clamp", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/clamp", "the first argument");
        if (!t) return std::unexpected(t.error());
        if (args[1] == False && args[2] == False)
            return std::unexpected(torch_error("torch/clamp: give min, max or both"));
        std::optional<Tensor> lo, hi;
        if (args[1] != False && !(lo = tensor_operand(heap, args[1])))
            return std::unexpected(torch_error("torch/clamp: min must be a number, a tensor or #f"));
        if (args[2] != False && !(hi = tensor_operand(heap, args[2])))
            return std::unexpected(torch_error("torch/clamp: max must be a number, a tensor or #f"));
        return factory::make_tensor(heap, ::torch::clamp(*t, lo, hi));
    });

    /// (torch/matmul a b)
    def("torch/matmul", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* a = get_tensor(heap, args[0]);
        auto* b = get_tensor(heap, args[1]);
        if (!a || !b) return std::unexpected(torch_error("torch/matmul: tensor arguments required"));
        return factory::make_tensor(heap, ::torch::matmul(a->tensor, b->tensor));
    });

    /// (torch/dot a b)
    def("torch/dot", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* a = get_tensor(heap, args[0]);
        auto* b = get_tensor(heap, args[1]);
        if (!a || !b) return std::unexpected(torch_error("torch/dot: tensor arguments required"));
        return factory::make_tensor(heap, ::torch::dot(a->tensor.flatten(), b->tensor.flatten()));
    });

    /// (torch/bmm a b): batched matrix product, (b n m) x (b m p) -> (b n p)
    def("torch/bmm", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto* a = get_tensor(heap, args[0]);
        auto* b = get_tensor(heap, args[1]);
        if (!a || !b) return std::unexpected(torch_error("torch/bmm: tensor arguments required"));
        return factory::make_tensor(heap, ::torch::bmm(a->tensor, b->tensor));
    });

    /// Linear algebra / distributions

    /// (torch/cholesky cov)
    def("torch/cholesky", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* cov = get_tensor(heap, args[0]);
        if (!cov) return std::unexpected(torch_error("torch/cholesky: tensor required"));

        if (cov->tensor.dim() < 2)
            return std::unexpected(torch_error("torch/cholesky: expected a matrix or batch of matrices"));
        auto n = cov->tensor.size(-1);
        auto m = cov->tensor.size(-2);
        if (n != m)
            return std::unexpected(torch_error("torch/cholesky: covariance matrix must be square"));

        return factory::make_tensor(heap, ::torch::linalg_cholesky(cov->tensor));
    });

    /// (torch/matrix-exp t)
    def("torch/matrix-exp", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/matrix-exp: tensor required"));

        return factory::make_tensor(heap, ::torch::linalg_matrix_exp(t->tensor));
    });

    /**
     * (torch/mvnormal mean cov)
     *   Draw one sample from N(mean, cov), where cov is SPD.
     *   Supports vector/batched-vector means and matrix/batched-matrix covariances.
     */
    def("torch/mvnormal", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* mean = get_tensor(heap, args[0]);
        auto* cov  = get_tensor(heap, args[1]);
        if (!mean || !cov) return std::unexpected(torch_error("torch/mvnormal: tensor arguments required"));

        if (cov->tensor.dim() < 2)
            return std::unexpected(torch_error("torch/mvnormal: covariance must be a matrix or batch of matrices"));
        auto d = cov->tensor.size(-1);
        if (cov->tensor.size(-2) != d)
            return std::unexpected(torch_error("torch/mvnormal: covariance matrix must be square"));
        if (mean->tensor.dim() < 1)
            return std::unexpected(torch_error("torch/mvnormal: mean must be a vector or batch of vectors"));
        if (mean->tensor.size(-1) != d)
            return std::unexpected(torch_error("torch/mvnormal: mean dimension must match covariance size"));

        if (mean->tensor.dim() + 1 != cov->tensor.dim())
            return std::unexpected(torch_error("torch/mvnormal: expected cov rank = mean rank + 1"));
        for (int64_t i = 0; i < mean->tensor.dim() - 1; ++i) {
            if (mean->tensor.size(i) != cov->tensor.size(i))
                return std::unexpected(torch_error("torch/mvnormal: batch dimensions of mean and covariance must match"));
        }
        if (mean->tensor.device() != cov->tensor.device())
            return std::unexpected(torch_error("torch/mvnormal: mean and covariance must be on the same device"));
        if (mean->tensor.scalar_type() != cov->tensor.scalar_type())
            return std::unexpected(torch_error("torch/mvnormal: mean and covariance must have the same dtype"));

        if (!mean->tensor.is_floating_point() || !cov->tensor.is_floating_point())
            return std::unexpected(torch_error("torch/mvnormal: mean and covariance must be floating-point tensors"));

        auto chol = ::torch::linalg_cholesky(cov->tensor);
        auto eps = ::torch::randn(mean->tensor.sizes(), mean->tensor.options());
        auto sample = mean->tensor + ::torch::matmul(chol, eps.unsqueeze(-1)).squeeze(-1);
        return factory::make_tensor(heap, std::move(sample));
    });

    /// Unary ops: (torch/<name> t)

    auto def_unary = [&def, rt](std::string name, auto op) {
        def(name, 1, false, [rt, name, op](Args args) -> std::expected<LispVal, RuntimeError> {
            auto& heap = rt.heap();
            auto* t = get_tensor(heap, args[0]);
            if (!t) return std::unexpected(torch_error(name + ": tensor required"));
            return factory::make_tensor(heap, op(t->tensor));
        });
    };
    def_unary("torch/neg", [](const Tensor& t) { return -t; });
    def_unary("torch/abs", [](const Tensor& t) { return ::torch::abs(t); });
    def_unary("torch/exp", [](const Tensor& t) { return ::torch::exp(t); });
    def_unary("torch/log", [](const Tensor& t) { return ::torch::log(t); });
    def_unary("torch/sqrt", [](const Tensor& t) { return ::torch::sqrt(t); });
    def_unary("torch/square", [](const Tensor& t) { return ::torch::square(t); });
    def_unary("torch/relu", [](const Tensor& t) { return ::torch::relu(t); });
    def_unary("torch/sigmoid", [](const Tensor& t) { return ::torch::sigmoid(t); });
    def_unary("torch/tanh", [](const Tensor& t) { return ::torch::tanh(t); });
    def_unary("torch/logical-not", [](const Tensor& t) { return ::torch::logical_not(t); });

    /// (torch/softmax t dim)
    def("torch/softmax", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        auto dim = to_int64(args[1], heap);
        if (!t || !dim) return std::unexpected(torch_error("torch/softmax: (tensor, dim) required"));
        return factory::make_tensor(heap, ::torch::softmax(t->tensor, *dim));
    });

    /// Shape ops

    def("torch/shape", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/shape: tensor required"));
        auto sizes = t->tensor.sizes();
        /// The list built so far is held only in `result` while the next cell allocates.
        auto roots = heap.make_external_root_frame();
        LispVal result = Nil;
        for (int64_t i = static_cast<int64_t>(sizes.size()) - 1; i >= 0; --i) {
            auto enc = ops::encode(sizes[i]);
            if (!enc) return std::unexpected(torch_error("torch/shape: encode error"));
            auto cell = memory::factory::make_cons(heap, *enc, result);
            if (!cell) return std::unexpected(torch_error("torch/shape: allocation error"));
            result = *cell;
            roots.push(result);
        }
        return result;
    });

    /// (torch/reshape t shape-list)
    def("torch/reshape", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/reshape: tensor required"));
        auto shape = list_to_shape(args[1], heap);
        return factory::make_tensor(heap, t->tensor.reshape(shape));
    });

    /// (torch/transpose t dim0 dim1)
    def("torch/transpose", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        auto d0 = to_int64(args[1], heap), d1 = to_int64(args[2], heap);
        if (!t || !d0 || !d1) return std::unexpected(torch_error("torch/transpose: (tensor, dim0, dim1) required"));
        return factory::make_tensor(heap, t->tensor.transpose(*d0, *d1));
    });

    /// (torch/squeeze t)
    def("torch/squeeze", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/squeeze: tensor required"));
        return factory::make_tensor(heap, t->tensor.squeeze());
    });

    /// (torch/unsqueeze t dim)
    def("torch/unsqueeze", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        auto d = to_int64(args[1], heap);
        if (!t || !d) return std::unexpected(torch_error("torch/unsqueeze: (tensor, dim) required"));
        return factory::make_tensor(heap, t->tensor.unsqueeze(*d));
    });

    /// (torch/cat tensor-list dim)
    def("torch/cat", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto tensors = tensor_list(heap, args[0], "torch/cat");
        if (!tensors) return std::unexpected(tensors.error());
        auto dim = int_arg(heap, args[1], "torch/cat", "dim");
        if (!dim) return std::unexpected(dim.error());
        return factory::make_tensor(heap, ::torch::cat(*tensors, *dim));
    });

    /// (torch/stack tensor-list dim): join equal-shaped tensors along a new dimension
    def("torch/stack", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto tensors = tensor_list(heap, args[0], "torch/stack");
        if (!tensors) return std::unexpected(tensors.error());
        auto dim = int_arg(heap, args[1], "torch/stack", "dim");
        if (!dim) return std::unexpected(dim.error());
        return factory::make_tensor(heap, ::torch::stack(*tensors, *dim));
    });

    /// (torch/narrow t dim start length): a view of `length` entries of dim from start
    def("torch/narrow", 4, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/narrow", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto dim = int_arg(heap, args[1], "torch/narrow", "dim");
        auto start = int_arg(heap, args[2], "torch/narrow", "start");
        auto length = int_arg(heap, args[3], "torch/narrow", "length");
        if (!dim) return std::unexpected(dim.error());
        if (!start) return std::unexpected(start.error());
        if (!length) return std::unexpected(length.error());
        return factory::make_tensor(heap, t->narrow(*dim, *start, *length));
    });

    /// (torch/flatten t [start-dim [end-dim]]): dims start..end (default all) merged into one
    def("torch/flatten", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/flatten", "the first argument");
        if (!t) return std::unexpected(t.error());
        if (args.size() > 3) return std::unexpected(torch_error("torch/flatten: too many arguments"));
        int64_t start = 0, end = -1;
        if (args.size() > 1) {
            auto s = int_arg(heap, args[1], "torch/flatten", "start-dim");
            if (!s) return std::unexpected(s.error());
            start = *s;
        }
        if (args.size() > 2) {
            auto e = int_arg(heap, args[2], "torch/flatten", "end-dim");
            if (!e) return std::unexpected(e.error());
            end = *e;
        }
        return factory::make_tensor(heap, t->flatten(start, end));
    });

    /// (torch/expand t shape-list): a view repeating size-1 dims to shape; -1 keeps a dim
    def("torch/expand", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/expand", "the first argument");
        if (!t) return std::unexpected(t.error());
        return factory::make_tensor(heap, t->expand(list_to_shape(args[1], heap)));
    });

    /// (torch/contiguous t): t, or a copy laid out contiguously if t is a strided view
    def_unary("torch/contiguous", [](const Tensor& t) { return t.contiguous(); });

    /// (torch/index-select t dim index): the entries of dim at the integer tensor index (1-D)
    def("torch/index-select", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/index-select", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto dim = int_arg(heap, args[1], "torch/index-select", "dim");
        if (!dim) return std::unexpected(dim.error());
        auto index = tensor_arg(heap, args[2], "torch/index-select", "index");
        if (!index) return std::unexpected(index.error());
        return factory::make_tensor(heap, ::torch::index_select(*t, *dim, *index));
    });

    /// (torch/gather t dim index): out[i][j] = t[index[i][j]][j] for dim 0, and so on
    def("torch/gather", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/gather", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto dim = int_arg(heap, args[1], "torch/gather", "dim");
        if (!dim) return std::unexpected(dim.error());
        auto index = tensor_arg(heap, args[2], "torch/gather", "index");
        if (!index) return std::unexpected(index.error());
        return factory::make_tensor(heap, ::torch::gather(*t, *dim, *index));
    });

    /// (torch/index t i): t[i] with i an integer or bool tensor, on dim 0
    def("torch/index", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/index", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto i = tensor_arg(heap, args[1], "torch/index", "the index");
        if (!i) return std::unexpected(i.error());
        return factory::make_tensor(heap, t->index({*i}));
    });

    /// (torch/masked-select t mask): the entries where the bool mask is true, as a 1-D tensor
    def("torch/masked-select", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/masked-select", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto mask = tensor_arg(heap, args[1], "torch/masked-select", "the mask");
        if (!mask) return std::unexpected(mask.error());
        return factory::make_tensor(heap, ::torch::masked_select(*t, *mask));
    });

    /// (torch/fact-table->tensor ft col-idxs)
    def("torch/fact-table->tensor", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* ft = get_fact_table(heap, args[0]);
        if (!ft) return std::unexpected(torch_error("torch/fact-table->tensor: fact-table required"));

        std::vector<int64_t> col_indices;
        LispVal cols = args[1];
        while (cols != Nil) {
            if (!ops::is_boxed(cols) || ops::tag(cols) != Tag::HeapObject)
                return std::unexpected(torch_error("torch/fact-table->tensor: proper list of column indices required"));
            auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(cols));
            if (!cons)
                return std::unexpected(torch_error("torch/fact-table->tensor: proper list of column indices required"));

            auto col = to_int64(cons->car, heap);
            if (!col || *col < 0)
                return std::unexpected(torch_error("torch/fact-table->tensor: non-negative integer column index required"));
            if (static_cast<std::size_t>(*col) >= ft->columns.size())
                return std::unexpected(torch_error("torch/fact-table->tensor: column index out of range"));

            col_indices.push_back(*col);
            cols = cons->cdr;
        }

        auto live_rows = ft->live_rows();
        const int64_t row_count = static_cast<int64_t>(live_rows.size());
        const int64_t col_count = static_cast<int64_t>(col_indices.size());

        auto tensor = ::torch::zeros({row_count, col_count}, ::torch::kFloat64);
        auto* data = tensor.data_ptr<double>();
        for (int64_t r = 0; r < row_count; ++r) {
            const std::size_t row_id = live_rows[static_cast<std::size_t>(r)];
            for (int64_t c = 0; c < col_count; ++c) {
                const std::size_t col_id = static_cast<std::size_t>(col_indices[static_cast<std::size_t>(c)]);
                auto n = classify_numeric(ft->columns[col_id][row_id], heap);
                if (!n.is_valid())
                    return std::unexpected(torch_error("torch/fact-table->tensor: non-numeric cell"));
                data[r * col_count + c] = n.as_double();
            }
        }
        return factory::make_tensor(heap, tensor.to(c10::get_default_dtype_as_scalartype()));
    });

    /// (torch/column-l2-norm t axis)
    def("torch/column-l2-norm", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/column-l2-norm: tensor required"));

        auto axis = to_int64(args[1], heap);
        if (!axis) return std::unexpected(torch_error("torch/column-l2-norm: integer axis required"));

        auto squared = t->tensor * t->tensor;
        auto summed = squared.sum(*axis);
        return factory::make_tensor(heap, ::torch::sqrt(summed));
    });

    /// Reductions

    /// (torch/sum t)
    def("torch/sum", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/sum: tensor required"));
        return factory::make_tensor(heap, t->tensor.sum());
    });

    /// (torch/mean t)
    def("torch/mean", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/mean: tensor required"));
        return factory::make_tensor(heap, t->tensor.mean());
    });

    /// (torch/max t)
    def("torch/max", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/max: tensor required"));
        return factory::make_tensor(heap, t->tensor.max());
    });

    /// (torch/min t)
    def("torch/min", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/min: tensor required"));
        return factory::make_tensor(heap, t->tensor.min());
    });

    /// (torch/argmax t)
    def("torch/argmax", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/argmax: tensor required"));
        return factory::make_tensor(heap, t->tensor.argmax());
    });

    /// (torch/argmin t)
    def("torch/argmin", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/argmin: tensor required"));
        return factory::make_tensor(heap, t->tensor.argmin());
    });

    /// (torch/cumsum t dim): running sums along dim (integer and bool tensors sum in int64)
    def("torch/cumsum", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto t = tensor_arg(heap, args[0], "torch/cumsum", "the first argument");
        if (!t) return std::unexpected(t.error());
        auto dim = int_arg(heap, args[1], "torch/cumsum", "dim");
        if (!dim) return std::unexpected(dim.error());
        return factory::make_tensor(heap, ::torch::cumsum(*t, *dim));
    });

    /// (torch/any t [dim]) and (torch/all t [dim]): bool tensors, whole tensor or along dim
    const auto def_any_all = [&def, rt](std::string name, bool all) {
        def(name, 1, true, [rt, name, all](Args args) -> std::expected<LispVal, RuntimeError> {
            auto& heap = rt.heap();
            auto t = tensor_arg(heap, args[0], name, "the first argument");
            if (!t) return std::unexpected(t.error());
            if (args.size() > 2) return std::unexpected(torch_error(name + ": too many arguments"));
            if (args.size() == 1) return factory::make_tensor(heap, all ? t->all() : t->any());
            auto dim = int_arg(heap, args[1], name, "dim");
            if (!dim) return std::unexpected(dim.error());
            return factory::make_tensor(heap, all ? t->all(*dim) : t->any(*dim));
        });
    };
    def_any_all("torch/any", false);
    def_any_all("torch/all", true);

    /// Conversion

    def("torch/item", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/item: tensor required"));
        if (t->tensor.numel() != 1)
            return std::unexpected(torch_error("torch/item: scalar tensor required"));
        auto values = tensor_values(t->tensor);
        if (!values) return std::unexpected(values.error());
        return values->front();
    });

    def("torch/to-list", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/to-list: tensor required"));
        return tensor_to_list(t->tensor, heap);
    });

    def("torch/numel", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/numel: tensor required"));
        return ops::encode(t->tensor.numel());
    });

    /// Autograd

    def("torch/requires-grad!", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/requires-grad!: tensor required"));
        t->tensor.set_requires_grad(args[1] != False && args[1] != Nil);
        return args[0];
    });

    def("torch/requires-grad?", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/requires-grad?: tensor required"));
        return t->tensor.requires_grad() ? True : False;
    });

    def("torch/detach", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/detach: tensor required"));
        return factory::make_tensor(heap, t->tensor.detach());
    });

    def("torch/backward", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/backward: tensor required"));
        t->tensor.backward();
        return Nil;
    });

    def("torch/grad", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/grad: tensor required"));
        auto g = t->tensor.grad();
        if (!g.defined()) return Nil;
        return factory::make_tensor(heap, g);
    });

    def("torch/zero-grad!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/zero-grad!: tensor required"));
        if (t->tensor.grad().defined()) t->tensor.grad().zero_();
        return Nil;
    });

    /// NN Layer constructors

    def("nn/linear", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto in_f = to_int64(args[0], heap), out_f = to_int64(args[1], heap);
        if (!in_f || !out_f) return std::unexpected(torch_error("nn/linear: (in, out) required"));
        auto mod = ::torch::nn::Linear(::torch::nn::LinearOptions(*in_f, *out_f));
        auto name = "Linear(" + std::to_string(*in_f) + ", " + std::to_string(*out_f) + ")";
        return factory::make_nn_module(heap, mod.ptr(), std::move(name));
    });

    def("nn/sequential", 0, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto seq = ::torch::nn::Sequential();
        for (size_t i = 0; i < args.size(); ++i) {
            auto* m = get_nn_module(heap, args[i]);
            if (!m) return std::unexpected(torch_error("nn/sequential: nn-module arguments required"));
            if (!m->forward_fn) return std::unexpected(torch_error("nn/sequential: module has no forward function"));
            /**
             * Wrap each sub-module's type-erased forward in a Functional node
             * because Sequential requires concrete module types with forward().
             */
            auto fn = m->forward_fn;
            seq->push_back("layer" + std::to_string(i),
                ::torch::nn::Functional([fn](::torch::Tensor t) { return fn(std::move(t)); }));
            /**
             * Also register the original module so its learnable parameters
             * (e.g. Linear weight/bias) are visible via parameters().
             * Functional wrappers are stateless and have no parameters.
             */
            if (!m->module->parameters().empty()) {
                seq->register_module("params" + std::to_string(i), m->module);
            }
        }
        return factory::make_nn_module(heap, seq.ptr(), "Sequential");
    });

    def("nn/relu-layer", 0, false, [rt]([[maybe_unused]] Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto mod = ::torch::nn::Functional(::torch::relu);
        return factory::make_nn_module(heap, mod.ptr(), "ReLU");
    });

    /// (nn/sigmoid-layer)
    def("nn/sigmoid-layer", 0, false, [rt]([[maybe_unused]] Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto mod = ::torch::nn::Sigmoid();
        return factory::make_nn_module(heap, mod.ptr(), "Sigmoid");
    });

    /// (nn/dropout rate)
    def("nn/dropout", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto rate = to_double(args[0], heap);
        if (!rate) return std::unexpected(torch_error("nn/dropout: rate required"));
        auto mod = ::torch::nn::Dropout(::torch::nn::DropoutOptions(*rate));
        return factory::make_nn_module(heap, mod.ptr(), "Dropout(" + std::to_string(*rate) + ")");
    });

    /// NN forward / parameters

    def("nn/forward", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* m = get_nn_module(heap, args[0]);
        auto* t = get_tensor(heap, args[1]);
        if (!m || !t) return std::unexpected(torch_error("nn/forward: (module, tensor) required"));
        if (!m->forward_fn) return std::unexpected(torch_error("nn/forward: module has no forward function"));
        auto output = m->forward_fn(t->tensor);
        return factory::make_tensor(heap, output);
    });

    def("nn/parameters", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* m = get_nn_module(heap, args[0]);
        if (!m) return std::unexpected(torch_error("nn/parameters: nn-module required"));
        /// Each new tensor and the list so far are held only in locals while the next object allocates.
        auto roots = heap.make_external_root_frame();
        LispVal result = Nil;
        auto params = m->module->parameters();
        for (int64_t i = static_cast<int64_t>(params.size()) - 1; i >= 0; --i) {
            auto tv = factory::make_tensor(heap, params[i]);
            if (!tv) return std::unexpected(torch_error("nn/parameters: allocation failed"));
            roots.push(*tv);
            auto cell = memory::factory::make_cons(heap, *tv, result);
            if (!cell) return std::unexpected(torch_error("nn/parameters: allocation failed"));
            result = *cell;
            roots.push(result);
        }
        return result;
    });

    def("nn/train!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* m = get_nn_module(heap, args[0]);
        if (!m) return std::unexpected(torch_error("nn/train!: nn-module required"));
        m->module->train();
        return args[0];
    });

    def("nn/eval!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* m = get_nn_module(heap, args[0]);
        if (!m) return std::unexpected(torch_error("nn/eval!: nn-module required"));
        m->module->eval();
        return args[0];
    });

    def("nn/module?", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        return get_nn_module(heap, args[0]) ? True : False;
    });

    /// Loss functions

    def("nn/mse-loss", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* p = get_tensor(heap, args[0]);
        auto* t = get_tensor(heap, args[1]);
        if (!p || !t) return std::unexpected(torch_error("nn/mse-loss: (prediction, target) required"));
        return factory::make_tensor(heap, ::torch::mse_loss(p->tensor, t->tensor));
    });

    def("nn/l1-loss", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* p = get_tensor(heap, args[0]);
        auto* t = get_tensor(heap, args[1]);
        if (!p || !t) return std::unexpected(torch_error("nn/l1-loss: (prediction, target) required"));
        return factory::make_tensor(heap, ::torch::l1_loss(p->tensor, t->tensor));
    });

    def("nn/cross-entropy-loss", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* p = get_tensor(heap, args[0]);
        auto* t = get_tensor(heap, args[1]);
        if (!p || !t) return std::unexpected(torch_error("nn/cross-entropy-loss: (input, target) required"));
        return factory::make_tensor(heap, ::torch::cross_entropy_loss(p->tensor, t->tensor));
    });

    /// Optimizers

    def("optim/sgd", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* m = get_nn_module(heap, args[0]);
        auto lr = to_double(args[1], heap);
        if (!m || !lr) return std::unexpected(torch_error("optim/sgd: (module, lr) required"));
        auto opt = std::make_shared<::torch::optim::SGD>(
            m->module->parameters(), ::torch::optim::SGDOptions(*lr));
        return factory::make_optimizer(heap, std::move(opt), "SGD(lr=" + std::to_string(*lr) + ")");
    });

    def("optim/adam", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* m = get_nn_module(heap, args[0]);
        auto lr = to_double(args[1], heap);
        if (!m || !lr) return std::unexpected(torch_error("optim/adam: (module, lr) required"));
        auto opt = std::make_shared<::torch::optim::Adam>(
            m->module->parameters(), ::torch::optim::AdamOptions(*lr));
        return factory::make_optimizer(heap, std::move(opt), "Adam(lr=" + std::to_string(*lr) + ")");
    });

    def("optim/step!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* o = get_optimizer(heap, args[0]);
        if (!o) return std::unexpected(torch_error("optim/step!: optimizer required"));
        o->optimizer->step();
        return Nil;
    });

    def("optim/zero-grad!", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* o = get_optimizer(heap, args[0]);
        if (!o) return std::unexpected(torch_error("optim/zero-grad!: optimizer required"));
        o->optimizer->zero_grad();
        return Nil;
    });

    def("optim/optimizer?", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        return get_optimizer(heap, args[0]) ? True : False;
    });

    /// Serialization

    /// (torch/save t path)
    def("torch/save", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/save: tensor required"));
        if (!ops::is_boxed(args[1]) || ops::tag(args[1]) != Tag::String)
            return std::unexpected(torch_error("torch/save: path string required"));
        auto sv = intern_table.get_string(ops::payload(args[1]));
        if (!sv) return std::unexpected(torch_error("torch/save: invalid path"));
        ::torch::save(t->tensor, std::string(*sv));
        return Nil;
    });

    def("torch/load", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        if (!ops::is_boxed(args[0]) || ops::tag(args[0]) != Tag::String)
            return std::unexpected(torch_error("torch/load: path string required"));
        auto sv = intern_table.get_string(ops::payload(args[0]));
        if (!sv) return std::unexpected(torch_error("torch/load: invalid path"));
        ::torch::Tensor t;
        ::torch::load(t, std::string(*sv));
        return factory::make_tensor(heap, std::move(t));
    });

    def("torch/print", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/print: tensor required"));
        std::cout << t->tensor << std::endl;
        return Nil;
    });

    /// Device management

    def("torch/cuda-available?", 0, false, []([[maybe_unused]] Args args) -> std::expected<LispVal, RuntimeError> {
        return ::torch::cuda::is_available() ? True : False;
    });

    def("torch/cuda-device-count", 0, false, []([[maybe_unused]] Args args) -> std::expected<LispVal, RuntimeError> {
        return ops::encode(static_cast<int64_t>(::torch::cuda::device_count()));
    });

    def("torch/device", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/device: tensor required"));
        std::ostringstream oss;
        oss << t->tensor.device();
        auto id = intern_table.intern(oss.str());
        if (!id) return std::unexpected(torch_error("torch/device: intern failed"));
        return ops::box(Tag::String, *id);
    });

    ///   device-string is e.g. "cpu", "cuda", "cuda:0", "cuda:1"
    def("torch/to-device", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        auto* t = get_tensor(heap, args[0]);
        if (!t) return std::unexpected(torch_error("torch/to-device: tensor required as first arg"));
        if (!ops::is_boxed(args[1]) || ops::tag(args[1]) != Tag::String)
            return std::unexpected(torch_error("torch/to-device: device string required as second arg"));
        auto sv = intern_table.get_string(ops::payload(args[1]));
        if (!sv) return std::unexpected(torch_error("torch/to-device: invalid device string"));
        auto device = ::torch::Device(std::string(*sv));
        return factory::make_tensor(heap, t->tensor.to(device));
    });

    def("nn/to-device", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        auto* m = get_nn_module(heap, args[0]);
        if (!m) return std::unexpected(torch_error("nn/to-device: nn-module required as first arg"));
        if (!ops::is_boxed(args[1]) || ops::tag(args[1]) != Tag::String)
            return std::unexpected(torch_error("nn/to-device: device string required as second arg"));
        auto sv = intern_table.get_string(ops::payload(args[1]));
        if (!sv) return std::unexpected(torch_error("nn/to-device: invalid device string"));
        auto device = ::torch::Device(std::string(*sv));
        m->module->to(device);
        return args[0];
    });
}


} ///< namespace eta::torch_bindings

