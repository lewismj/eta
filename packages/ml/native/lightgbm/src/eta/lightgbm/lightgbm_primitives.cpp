#include "eta/lightgbm/lightgbm_primitives.h"

#include "eta/lightgbm/lightgbm_model.h"
#include "eta/native/runtime_binding.h"
#include "eta/runtime/error.h"
#include "eta/runtime/factory.h"
#include "eta/runtime/nanbox.h"
#include "eta/runtime/string_view.h"
#include "eta/runtime/types/cons.h"
#include "eta/runtime/types/primitive.h"
#include "eta/runtime/types/vector.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eta::lightgbm_sidecar {

namespace {

using PrimitiveArgs = eta::runtime::types::PrimitiveArgs;
using PrimitiveFunc = eta::runtime::types::PrimitiveFunc;
using PrimitiveResult = std::expected<eta::runtime::nanbox::LispVal, eta::runtime::error::RuntimeError>;
using eta::runtime::error::RuntimeError;
using eta::runtime::error::RuntimeErrorCode;
using eta::runtime::error::VMError;
using eta::runtime::memory::heap::Heap;
using eta::runtime::memory::heap::ObjectKind;
using eta::runtime::nanbox::False;
using eta::runtime::nanbox::LispVal;
using eta::runtime::nanbox::Nil;
using eta::runtime::nanbox::True;
using eta::runtime::nanbox::Tag;
using eta::runtime::nanbox::ops::decode;
using eta::runtime::nanbox::ops::encode;
using eta::runtime::nanbox::ops::is_boxed;
using eta::runtime::nanbox::ops::payload;
using eta::runtime::nanbox::ops::sign_extend_fixnum;
using eta::runtime::nanbox::ops::tag;

struct NativeRuntime {
    void* runtime_context{nullptr};
    EtaAllocNativeObjectFnV1 alloc_native_object{nullptr};
    EtaGetNativeObjectFnV1 get_native_object{nullptr};
    eta::runtime::memory::intern::InternTable* intern_table{nullptr};
    Heap* heap{nullptr};
};

/// The runtime (heap, intern table, object allocator) of the call in
/// progress on this thread. Each runtime that binds the sidecar (the main VM
/// and every spawned actor's VM, each with its own heap) gets its own
/// primitives, which set this around the call.
thread_local const NativeRuntime* t_runtime = nullptr;
const NativeRuntime k_no_runtime{};

[[nodiscard]] const NativeRuntime& rt() {
    return t_runtime != nullptr ? *t_runtime : k_no_runtime;
}

extern "C" void dataset_destroy(void* user_data) {
    delete static_cast<DatasetModel*>(user_data);
}

extern "C" void booster_destroy(void* user_data) {
    delete static_cast<BoosterModel*>(user_data);
}

constexpr EtaNativeObjectVTable kDatasetVTable{
    .type_name = "lgbm-dataset",
    .destroy = &dataset_destroy,
    .trace = nullptr,
    .display = nullptr,
};

constexpr EtaNativeObjectVTable kBoosterVTable{
    .type_name = "lgbm-booster",
    .destroy = &booster_destroy,
    .trace = nullptr,
    .display = nullptr,
};

[[nodiscard]] RuntimeError type_error(std::string message) {
    return RuntimeError{VMError{RuntimeErrorCode::TypeError, std::move(message)}};
}

[[nodiscard]] RuntimeError internal_error(std::string message) {
    return RuntimeError{VMError{RuntimeErrorCode::InternalError, std::move(message)}};
}

[[nodiscard]] PrimitiveResult encode_fixnum(const std::int64_t value) {
    auto boxed = encode(value);
    if (!boxed) return std::unexpected(RuntimeError{boxed.error()});
    return *boxed;
}

[[nodiscard]] PrimitiveResult encode_flonum(const double value) {
    auto boxed = encode(value);
    if (!boxed) return std::unexpected(RuntimeError{boxed.error()});
    return *boxed;
}

template <typename Payload>
[[nodiscard]] Payload* get_payload(const LispVal value, const EtaNativeObjectVTable* vtable) {
    if (rt().runtime_context == nullptr || rt().get_native_object == nullptr) {
        return nullptr;
    }
    return static_cast<Payload*>(
        rt().get_native_object(rt().runtime_context, value, vtable));
}

[[nodiscard]] PrimitiveResult alloc_payload(const EtaNativeObjectVTable* vtable, void* payload_ptr) {
    if (rt().runtime_context == nullptr || rt().alloc_native_object == nullptr) {
        return std::unexpected(internal_error("lgbm: native-object allocator unavailable"));
    }

    std::uint64_t raw_value = 0;
    const int status = rt().alloc_native_object(
        rt().runtime_context,
        vtable,
        payload_ptr,
        &raw_value);
    if (status != ETA_NATIVE_STATUS_OK) {
        return std::unexpected(internal_error("lgbm: failed to allocate native object"));
    }
    return static_cast<LispVal>(raw_value);
}

[[nodiscard]] std::expected<double, RuntimeError> decode_scalar(
    const LispVal value,
    const char* who,
    const char* what) {
    double numeric = 0.0;
    if (is_boxed(value)) {
        if (tag(value) != Tag::Fixnum) {
            return std::unexpected(type_error(
                std::string(who) + ": " + what + " must be numeric"));
        }
        numeric = static_cast<double>(sign_extend_fixnum(payload(value)));
    } else {
        auto decoded = decode<double>(value);
        if (!decoded) {
            return std::unexpected(type_error(
                std::string(who) + ": " + what + " must be numeric"));
        }
        numeric = *decoded;
    }

    if (!std::isfinite(numeric)) {
        return std::unexpected(type_error(
            std::string(who) + ": " + what + " must be finite"));
    }
    return numeric;
}

[[nodiscard]] std::expected<std::int64_t, RuntimeError> decode_non_negative_int(
    const LispVal value,
    const char* who,
    const char* what) {
    auto scalar = decode_scalar(value, who, what);
    if (!scalar) return std::unexpected(scalar.error());

    const double integral = std::floor(*scalar);
    if (integral != *scalar) {
        return std::unexpected(type_error(
            std::string(who) + ": " + what + " must be an integer"));
    }
    if (integral < 0.0) {
        return std::unexpected(type_error(
            std::string(who) + ": " + what + " must be non-negative"));
    }
    if (integral > static_cast<double>((std::numeric_limits<std::int64_t>::max)())) {
        return std::unexpected(type_error(
            std::string(who) + ": " + what + " exceeds int64 range"));
    }
    return static_cast<std::int64_t>(integral);
}

[[nodiscard]] std::expected<std::string, RuntimeError> decode_path(
    const LispVal value,
    const char* who,
    const char* what) {
    if (!is_boxed(value) || tag(value) != Tag::String) {
        return std::unexpected(type_error(
            std::string(who) + ": " + what + " must be a string"));
    }

    if (rt().intern_table == nullptr) {
        return std::unexpected(internal_error("lgbm: runtime intern table unavailable"));
    }

    auto path = eta::runtime::StringView::try_from(value, *rt().intern_table);
    if (!path) {
        return std::unexpected(internal_error(
            std::string(who) + ": failed to decode string path"));
    }
    if (path->view().empty()) {
        return std::unexpected(type_error(
            std::string(who) + ": " + what + " must not be empty"));
    }
    return std::string(path->view());
}

/// The elements of a vector or proper list, in order.
[[nodiscard]] std::expected<std::vector<LispVal>, RuntimeError> sequence_elements(
    const LispVal value,
    const char* who,
    const char* what) {
    std::vector<LispVal> out;
    if (value == Nil) return out;
    if (rt().heap == nullptr) {
        return std::unexpected(internal_error("lgbm: runtime heap unavailable"));
    }
    if (!is_boxed(value) || tag(value) != Tag::HeapObject) {
        return std::unexpected(type_error(
            std::string(who) + ": " + what + " must be a list or vector"));
    }
    if (auto* vec = rt().heap->try_get_as<ObjectKind::Vector, eta::runtime::types::Vector>(
            payload(value))) {
        out = vec->elements;
        return out;
    }
    LispVal cur = value;
    while (cur != Nil) {
        auto* cons = (is_boxed(cur) && tag(cur) == Tag::HeapObject)
            ? rt().heap->try_get_as<ObjectKind::Cons, eta::runtime::types::Cons>(payload(cur))
            : nullptr;
        if (cons == nullptr) {
            return std::unexpected(type_error(
                std::string(who) + ": " + what + " must be a proper list or a vector"));
        }
        out.push_back(cons->car);
        cur = cons->cdr;
    }
    return out;
}

[[nodiscard]] std::expected<std::vector<double>, RuntimeError> decode_numbers(
    const LispVal value,
    const char* who,
    const char* what) {
    auto elems = sequence_elements(value, who, what);
    if (!elems) return std::unexpected(elems.error());
    std::vector<double> out;
    out.reserve(elems->size());
    for (const auto elem : *elems) {
        auto number = decode_scalar(elem, who, what);
        if (!number) return std::unexpected(number.error());
        out.push_back(*number);
    }
    return out;
}

/**
 * A dense row-major matrix decoded from a list or vector of rows, each a
 * list or vector of numbers of one width.
 */
struct DecodedMatrix {
    std::vector<double> values{};
    std::int32_t rows{0};
    std::int32_t cols{0};
};

[[nodiscard]] std::expected<DecodedMatrix, RuntimeError> decode_matrix(
    const LispVal value,
    const char* who) {
    auto rows = sequence_elements(value, who, "rows");
    if (!rows) return std::unexpected(rows.error());
    if (rows->empty()) {
        return std::unexpected(type_error(std::string(who) + ": rows must not be empty"));
    }
    if (rows->size() > static_cast<std::size_t>((std::numeric_limits<std::int32_t>::max)())) {
        return std::unexpected(type_error(std::string(who) + ": row count exceeds int32 limit"));
    }

    DecodedMatrix matrix;
    for (std::size_t i = 0; i < rows->size(); ++i) {
        auto row = decode_numbers((*rows)[i], who, "feature value");
        if (!row) return std::unexpected(row.error());
        if (i == 0) {
            if (row->empty()) {
                return std::unexpected(type_error(std::string(who) + ": feature rows must not be empty"));
            }
            if (row->size() > static_cast<std::size_t>((std::numeric_limits<std::int32_t>::max)())) {
                return std::unexpected(type_error(std::string(who) + ": feature count exceeds int32 limit"));
            }
            matrix.cols = static_cast<std::int32_t>(row->size());
            matrix.values.reserve(rows->size() * row->size());
        } else if (row->size() != static_cast<std::size_t>(matrix.cols)) {
            return std::unexpected(type_error(
                std::string(who) + ": all feature rows must have equal width (row "
                + std::to_string(i) + " has " + std::to_string(row->size()) + ", expected "
                + std::to_string(matrix.cols) + ")"));
        }
        matrix.values.insert(matrix.values.end(), row->begin(), row->end());
    }
    matrix.rows = static_cast<std::int32_t>(rows->size());
    return matrix;
}

/// The text of a symbol or string, or nullopt for any other value.
[[nodiscard]] std::optional<std::string> symbol_or_string_text(const LispVal value) {
    if (!is_boxed(value) || rt().intern_table == nullptr) return std::nullopt;
    if (tag(value) == Tag::Symbol) {
        auto interned = rt().intern_table->get_string(payload(value));
        if (!interned) return std::nullopt;
        return std::string(*interned);
    }
    if (tag(value) == Tag::String) {
        auto text = eta::runtime::StringView::try_from(value, *rt().intern_table);
        if (!text) return std::nullopt;
        return std::string(text->view());
    }
    return std::nullopt;
}

/// Trailing `'key value` pairs, keys as text.
[[nodiscard]] std::expected<std::vector<std::pair<std::string, LispVal>>, RuntimeError>
decode_options(const PrimitiveArgs args, const std::size_t first, const char* who) {
    std::vector<std::pair<std::string, LispVal>> options;
    if (args.size() <= first) return options;
    if ((args.size() - first) % 2u != 0u) {
        return std::unexpected(type_error(
            std::string(who) + ": options must be 'name value pairs"));
    }
    for (std::size_t i = first; i < args.size(); i += 2u) {
        auto key = symbol_or_string_text(args[i]);
        if (!key) {
            return std::unexpected(type_error(
                std::string(who) + ": option names must be symbols, as in 'num-iteration"));
        }
        options.emplace_back(std::move(*key), args[i + 1u]);
    }
    return options;
}

[[nodiscard]] std::expected<int, RuntimeError> decode_num_iteration(
    const LispVal value,
    const char* who) {
    auto n = decode_non_negative_int(value, who, "'num-iteration");
    if (!n) return std::unexpected(n.error());
    if (*n > static_cast<std::int64_t>((std::numeric_limits<int>::max)())) {
        return std::unexpected(type_error(std::string(who) + ": 'num-iteration exceeds int range"));
    }
    return static_cast<int>(*n);
}

[[nodiscard]] RuntimeError unknown_option(const char* who, const std::string& name, const char* known) {
    return type_error(
        std::string(who) + ": unknown option '" + name + "' (expected " + known + ")");
}

[[nodiscard]] std::string number_text(const double value) {
    std::array<char, 64> buffer{};
    const auto [ptr, ec] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    if (ec != std::errc{}) return std::to_string(value);
    return std::string(buffer.data(), ptr);
}

/// One parameter value as LightGBM text: numbers, #t/#f, symbols, strings,
/// or a list/vector of those joined with commas (e.g. label_gain).
[[nodiscard]] std::expected<std::string, RuntimeError> parameter_value_text(
    const LispVal value,
    const std::string& key,
    const bool allow_sequence = true) {
    if (value == True) return std::string("true");
    if (value == False) return std::string("false");
    if (auto text = symbol_or_string_text(value)) return *text;
    if (is_boxed(value) && tag(value) == Tag::Fixnum) {
        return std::to_string(sign_extend_fixnum(payload(value)));
    }
    if (!is_boxed(value)) {
        auto number = decode_scalar(value, "lgbm/booster-create", "parameter value");
        if (!number) return std::unexpected(number.error());
        return number_text(*number);
    }
    if (allow_sequence && tag(value) == Tag::HeapObject) {
        auto elems = sequence_elements(value, "lgbm/booster-create", "parameter value");
        if (!elems) return std::unexpected(elems.error());
        std::string joined;
        for (const auto elem : *elems) {
            auto part = parameter_value_text(elem, key, false);
            if (!part) return std::unexpected(part.error());
            if (!joined.empty()) joined.push_back(',');
            joined.append(*part);
        }
        return joined;
    }
    return std::unexpected(type_error(
        "lgbm/booster-create: parameter '" + key
        + "' must be a number, boolean, symbol, string or list of those"));
}

[[nodiscard]] PrimitiveResult make_number_vector(const std::vector<double>& values,
                                                 const std::size_t begin,
                                                 const std::size_t count) {
    std::vector<LispVal> elems;
    elems.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto boxed = encode(values[begin + i]);
        if (!boxed) return std::unexpected(RuntimeError{boxed.error()});
        elems.push_back(*boxed);
    }
    auto vec = eta::runtime::memory::factory::make_vector(*rt().heap, std::move(elems));
    if (!vec) return std::unexpected(vec.error());
    return *vec;
}

/// A vector of row vectors, the matrix shape std.linalg uses.
[[nodiscard]] PrimitiveResult make_row_matrix(const PredictBatch& batch) {
    auto roots = rt().heap->make_external_root_frame();
    std::vector<LispVal> rows;
    rows.reserve(static_cast<std::size_t>(batch.rows));
    const auto width = static_cast<std::size_t>(batch.width);
    for (std::size_t r = 0; r < static_cast<std::size_t>(batch.rows); ++r) {
        auto row = make_number_vector(batch.values, r * width, width);
        if (!row) return row;
        roots.push(*row);
        rows.push_back(*row);
    }
    auto vec = eta::runtime::memory::factory::make_vector(*rt().heap, std::move(rows));
    if (!vec) return std::unexpected(vec.error());
    return *vec;
}

[[nodiscard]] PrimitiveResult box_dataset(DatasetModel dataset) {
    auto payload_ptr = std::make_unique<DatasetModel>(std::move(dataset));
    auto boxed = alloc_payload(&kDatasetVTable, payload_ptr.get());
    if (!boxed) return boxed;
    payload_ptr.release();
    return boxed;
}

[[nodiscard]] std::expected<std::pair<std::int32_t, std::int32_t>, RuntimeError>
decode_dataset_shape(const PrimitiveArgs args) {
    auto rows = decode_non_negative_int(args[0], "lgbm/dataset-from-list", "row count");
    if (!rows) return std::unexpected(rows.error());
    auto cols = decode_non_negative_int(args[1], "lgbm/dataset-from-list", "feature count");
    if (!cols) return std::unexpected(cols.error());

    if (*rows <= 0 || *cols <= 0) {
        return std::unexpected(type_error(
            "lgbm/dataset-from-list: row and feature counts must be positive"));
    }
    if (*rows > static_cast<std::int64_t>((std::numeric_limits<std::int32_t>::max)())) {
        return std::unexpected(type_error(
            "lgbm/dataset-from-list: row count exceeds int32 limit"));
    }
    if (*cols > static_cast<std::int64_t>((std::numeric_limits<std::int32_t>::max)())) {
        return std::unexpected(type_error(
            "lgbm/dataset-from-list: feature count exceeds int32 limit"));
    }

    return std::make_pair(static_cast<std::int32_t>(*rows), static_cast<std::int32_t>(*cols));
}

PrimitiveResult primitive_dataset_from_list(const PrimitiveArgs args) {
    if (args.size() < 2u) {
        return std::unexpected(type_error(
            "lgbm/dataset-from-list: expected row count, feature count, labels, and features"));
    }

    auto shape = decode_dataset_shape(args);
    if (!shape) return std::unexpected(shape.error());

    const std::int32_t row_count = shape->first;
    const std::int32_t feature_count = shape->second;
    const std::size_t label_count = static_cast<std::size_t>(row_count);
    const std::size_t feature_value_count =
        static_cast<std::size_t>(row_count) * static_cast<std::size_t>(feature_count);
    const std::size_t expected_arg_count = 2u + label_count + feature_value_count;

    if (args.size() != expected_arg_count) {
        return std::unexpected(type_error(
            "lgbm/dataset-from-list: flattened argument count does not match row/feature counts"));
    }

    std::vector<float> labels;
    labels.reserve(label_count);
    for (std::size_t i = 0; i < label_count; ++i) {
        auto label = decode_scalar(
            args[2u + i],
            "lgbm/dataset-from-list",
            "label");
        if (!label) return std::unexpected(label.error());
        labels.push_back(static_cast<float>(*label));
    }

    std::vector<double> features;
    features.reserve(feature_value_count);
    for (std::size_t i = 0; i < feature_value_count; ++i) {
        auto value = decode_scalar(
            args[2u + label_count + i],
            "lgbm/dataset-from-list",
            "feature value");
        if (!value) return std::unexpected(value.error());
        features.push_back(*value);
    }

    auto dataset = make_dataset_from_lists(
        std::move(features),
        std::move(labels),
        row_count,
        feature_count);
    if (!dataset) {
        return std::unexpected(internal_error(
            "lgbm/dataset-from-list: " + dataset.error()));
    }

    auto payload_ptr = std::make_unique<DatasetModel>(std::move(*dataset));
    auto boxed = alloc_payload(&kDatasetVTable, payload_ptr.get());
    if (!boxed) return boxed;
    payload_ptr.release();
    return boxed;
}

PrimitiveResult primitive_dataset_from_rows(const PrimitiveArgs args) {
    constexpr const char* who = "lgbm/dataset-from-rows";
    if (args.size() != 2u) {
        return std::unexpected(type_error(std::string(who) + ": expected feature rows and labels"));
    }
    auto matrix = decode_matrix(args[0], who);
    if (!matrix) return std::unexpected(matrix.error());
    auto labels = decode_numbers(args[1], who, "label");
    if (!labels) return std::unexpected(labels.error());
    if (labels->size() != static_cast<std::size_t>(matrix->rows)) {
        return std::unexpected(type_error(
            std::string(who) + ": " + std::to_string(matrix->rows) + " feature rows but "
            + std::to_string(labels->size()) + " labels"));
    }

    std::vector<float> float_labels(labels->begin(), labels->end());
    auto dataset = make_dataset_from_lists(
        std::move(matrix->values),
        std::move(float_labels),
        matrix->rows,
        matrix->cols);
    if (!dataset) {
        return std::unexpected(internal_error(std::string(who) + ": " + dataset.error()));
    }
    return box_dataset(std::move(*dataset));
}

PrimitiveResult primitive_dataset_set_group(const PrimitiveArgs args) {
    constexpr const char* who = "lgbm/dataset-set-group!";
    if (args.size() != 2u) {
        return std::unexpected(type_error(std::string(who) + ": expected dataset and group sizes"));
    }
    auto* dataset = get_payload<DatasetModel>(args[0], &kDatasetVTable);
    if (dataset == nullptr) {
        return std::unexpected(type_error(std::string(who) + ": expected lgbm dataset"));
    }
    auto elems = sequence_elements(args[1], who, "group sizes");
    if (!elems) return std::unexpected(elems.error());
    std::vector<std::int32_t> sizes;
    sizes.reserve(elems->size());
    for (const auto elem : *elems) {
        auto size = decode_non_negative_int(elem, who, "group size");
        if (!size) return std::unexpected(size.error());
        if (*size > static_cast<std::int64_t>((std::numeric_limits<std::int32_t>::max)())) {
            return std::unexpected(type_error(std::string(who) + ": group size exceeds int32 limit"));
        }
        sizes.push_back(static_cast<std::int32_t>(*size));
    }
    auto set = set_dataset_group(*dataset, std::move(sizes));
    if (!set) return std::unexpected(type_error(std::string(who) + ": " + set.error()));
    return args[0];
}

PrimitiveResult primitive_booster_create(const PrimitiveArgs args) {
    constexpr const char* who = "lgbm/booster-create";
    if (args.empty()) {
        return std::unexpected(type_error("lgbm/booster-create: expected dataset argument"));
    }

    auto* dataset = get_payload<DatasetModel>(args[0], &kDatasetVTable);
    if (dataset == nullptr) {
        return std::unexpected(type_error("lgbm/booster-create: expected lgbm dataset"));
    }

    auto options = decode_options(args, 1u, who);
    if (!options) return std::unexpected(options.error());
    std::vector<BoosterParameter> overrides;
    overrides.reserve(options->size());
    for (const auto& [name, value] : *options) {
        auto text = parameter_value_text(value, name);
        if (!text) return std::unexpected(text.error());
        overrides.push_back(BoosterParameter{.key = name, .value = std::move(*text)});
    }
    auto parameters = build_booster_parameters(overrides);
    if (!parameters) return std::unexpected(type_error(std::string(who) + ": " + parameters.error()));

    auto booster = make_booster(*dataset, *parameters);
    if (!booster) {
        return std::unexpected(internal_error(
            "lgbm/booster-create: " + booster.error()));
    }

    auto payload_ptr = std::make_unique<BoosterModel>(std::move(*booster));
    auto boxed = alloc_payload(&kBoosterVTable, payload_ptr.get());
    if (!boxed) return boxed;
    payload_ptr.release();
    return boxed;
}

PrimitiveResult primitive_train(const PrimitiveArgs args) {
    if (args.size() != 2u) {
        return std::unexpected(type_error("lgbm/train!: expected booster and dataset"));
    }

    auto* booster = get_payload<BoosterModel>(args[0], &kBoosterVTable);
    auto* dataset = get_payload<DatasetModel>(args[1], &kDatasetVTable);
    if (booster == nullptr || dataset == nullptr) {
        return std::unexpected(type_error("lgbm/train!: invalid booster or dataset"));
    }

    auto trained = train_one_round(*booster, *dataset);
    if (!trained) {
        return std::unexpected(internal_error(
            "lgbm/train!: " + trained.error()));
    }
    return args[0];
}

PrimitiveResult primitive_predict(const PrimitiveArgs args) {
    if (args.size() < 2u) {
        return std::unexpected(type_error(
            "lgbm/predict: expected booster and at least one feature value"));
    }

    auto* booster = get_payload<BoosterModel>(args[0], &kBoosterVTable);
    if (booster == nullptr) {
        return std::unexpected(type_error("lgbm/predict: expected lgbm booster"));
    }

    std::vector<double> feature_row;
    feature_row.reserve(args.size() - 1u);
    for (std::size_t i = 1u; i < args.size(); ++i) {
        auto value = decode_scalar(args[i], "lgbm/predict", "feature value");
        if (!value) return std::unexpected(value.error());
        feature_row.push_back(*value);
    }

    auto prediction = predict_raw(*booster, feature_row);
    if (!prediction) {
        return std::unexpected(internal_error(
            "lgbm/predict: " + prediction.error()));
    }
    return encode_flonum(*prediction);
}

PrimitiveResult primitive_save(const PrimitiveArgs args) {
    if (args.size() != 2u) {
        return std::unexpected(type_error("lgbm/save: expected booster and output path"));
    }

    auto* booster = get_payload<BoosterModel>(args[0], &kBoosterVTable);
    if (booster == nullptr) {
        return std::unexpected(type_error("lgbm/save: expected lgbm booster"));
    }

    auto path = decode_path(args[1], "lgbm/save", "second argument");
    if (!path) return std::unexpected(path.error());

    auto serialized = serialize_booster(*booster);
    if (!serialized) {
        return std::unexpected(internal_error(
            "lgbm/save: " + serialized.error()));
    }

    std::ofstream out(*path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return std::unexpected(internal_error(
            "lgbm/save: failed to open output path '" + *path + "'"));
    }
    out.write(serialized->data(), static_cast<std::streamsize>(serialized->size()));
    if (!out.good()) {
        return std::unexpected(internal_error(
            "lgbm/save: failed to write model to '" + *path + "'"));
    }
    return Nil;
}

PrimitiveResult primitive_load(const PrimitiveArgs args) {
    if (args.size() != 1u) {
        return std::unexpected(type_error("lgbm/load: expected input path"));
    }

    auto path = decode_path(args[0], "lgbm/load", "first argument");
    if (!path) return std::unexpected(path.error());

    std::ifstream in(*path, std::ios::binary);
    if (!in.is_open()) {
        return std::unexpected(internal_error(
            "lgbm/load: failed to open input path '" + *path + "'"));
    }
    std::string serialized(
        (std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>());
    if (in.bad()) {
        return std::unexpected(internal_error(
            "lgbm/load: failed to read model from '" + *path + "'"));
    }

    auto loaded = deserialize_booster(serialized);
    if (!loaded) {
        return std::unexpected(internal_error(
            "lgbm/load: " + loaded.error()));
    }

    auto payload_ptr = std::make_unique<BoosterModel>(std::move(*loaded));
    auto boxed = alloc_payload(&kBoosterVTable, payload_ptr.get());
    if (!boxed) return boxed;
    payload_ptr.release();
    return boxed;
}

PrimitiveResult primitive_eval(const PrimitiveArgs args) {
    constexpr const char* who = "lgbm/eval";
    if (args.size() < 2u) {
        return std::unexpected(type_error("lgbm/eval: expected booster and dataset"));
    }

    auto* booster = get_payload<BoosterModel>(args[0], &kBoosterVTable);
    auto* dataset = get_payload<DatasetModel>(args[1], &kDatasetVTable);
    if (booster == nullptr || dataset == nullptr) {
        return std::unexpected(type_error("lgbm/eval: invalid booster or dataset"));
    }

    auto options = decode_options(args, 2u, who);
    if (!options) return std::unexpected(options.error());
    EvalOptions eval_options;
    for (const auto& [name, value] : *options) {
        if (name == "metric") {
            auto metric = symbol_or_string_text(value);
            if (!metric) {
                return std::unexpected(type_error(
                    "lgbm/eval: 'metric must be a symbol or string, as in \"ndcg@5\""));
            }
            eval_options.metric = std::move(*metric);
        } else if (name == "num-iteration") {
            auto n = decode_num_iteration(value, who);
            if (!n) return std::unexpected(n.error());
            eval_options.num_iteration = *n;
        } else {
            return std::unexpected(unknown_option(who, name, "'metric or 'num-iteration"));
        }
    }

    auto score = eval_score(*booster, *dataset, eval_options);
    if (!score) {
        return std::unexpected(internal_error(
            "lgbm/eval: " + score.error()));
    }
    return encode_flonum(*score);
}

PrimitiveResult primitive_num_trees(const PrimitiveArgs args) {
    if (args.size() != 1u) {
        return std::unexpected(type_error("lgbm/num-trees: expected booster"));
    }

    auto* booster = get_payload<BoosterModel>(args[0], &kBoosterVTable);
    if (booster == nullptr) {
        return std::unexpected(type_error("lgbm/num-trees: expected lgbm booster"));
    }

    auto trees = num_trees(*booster);
    if (!trees) {
        return std::unexpected(internal_error(
            "lgbm/num-trees: " + trees.error()));
    }
    if (*trees > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())) {
        return std::unexpected(internal_error(
            "lgbm/num-trees: value exceeds Eta fixnum range"));
    }
    return encode_fixnum(static_cast<std::int64_t>(*trees));
}

PrimitiveResult primitive_feature_importance(const PrimitiveArgs args) {
    if (args.size() != 1u) {
        return std::unexpected(type_error("lgbm/feature-importance: expected booster"));
    }

    auto* booster = get_payload<BoosterModel>(args[0], &kBoosterVTable);
    if (booster == nullptr) {
        return std::unexpected(type_error("lgbm/feature-importance: expected lgbm booster"));
    }

    auto importance = feature_importance_scalar(*booster);
    if (!importance) {
        return std::unexpected(internal_error(
            "lgbm/feature-importance: " + importance.error()));
    }
    return encode_flonum(*importance);
}

/// Shared by lgbm/predict-batch and lgbm/predict-contrib.
[[nodiscard]] PrimitiveResult predict_rows(const PrimitiveArgs args,
                                           const char* who,
                                           const bool contrib) {
    if (args.size() < 2u) {
        return std::unexpected(type_error(std::string(who) + ": expected booster and feature rows"));
    }
    auto* booster = get_payload<BoosterModel>(args[0], &kBoosterVTable);
    if (booster == nullptr) {
        return std::unexpected(type_error(std::string(who) + ": expected lgbm booster"));
    }
    auto matrix = decode_matrix(args[1], who);
    if (!matrix) return std::unexpected(matrix.error());

    auto options = decode_options(args, 2u, who);
    if (!options) return std::unexpected(options.error());
    PredictOptions predict_options{
        .kind = contrib ? PredictKind::Contrib : PredictKind::Normal,
    };
    for (const auto& [name, value] : *options) {
        if (name == "num-iteration") {
            auto n = decode_num_iteration(value, who);
            if (!n) return std::unexpected(n.error());
            predict_options.num_iteration = *n;
        } else if (!contrib && name == "raw-score") {
            if (value != True && value != False) {
                return std::unexpected(type_error(std::string(who) + ": 'raw-score must be #t or #f"));
            }
            predict_options.kind = value == True ? PredictKind::Raw : PredictKind::Normal;
        } else {
            return std::unexpected(unknown_option(
                who, name, contrib ? "'num-iteration" : "'num-iteration or 'raw-score"));
        }
    }

    auto batch = predict_batch(*booster, matrix->values, matrix->rows, matrix->cols, predict_options);
    if (!batch) return std::unexpected(internal_error(std::string(who) + ": " + batch.error()));

    if (!contrib && batch->width == 1) {
        return make_number_vector(batch->values, 0u, batch->values.size());
    }
    return make_row_matrix(*batch);
}

PrimitiveResult primitive_predict_batch(const PrimitiveArgs args) {
    return predict_rows(args, "lgbm/predict-batch", false);
}

PrimitiveResult primitive_predict_contrib(const PrimitiveArgs args) {
    return predict_rows(args, "lgbm/predict-contrib", true);
}

PrimitiveResult primitive_current_iteration(const PrimitiveArgs args) {
    if (args.size() != 1u) {
        return std::unexpected(type_error("lgbm/current-iteration: expected booster"));
    }
    auto* booster = get_payload<BoosterModel>(args[0], &kBoosterVTable);
    if (booster == nullptr) {
        return std::unexpected(type_error("lgbm/current-iteration: expected lgbm booster"));
    }
    auto iteration = current_iteration(*booster);
    if (!iteration) {
        return std::unexpected(internal_error("lgbm/current-iteration: " + iteration.error()));
    }
    return encode_fixnum(*iteration);
}

/// One runtime's primitives: each call runs with that runtime's binding.
struct BoundPrimitives {
    NativeRuntime runtime;
    PrimitiveFunc dataset_from_list;
    PrimitiveFunc dataset_from_rows;
    PrimitiveFunc dataset_set_group;
    PrimitiveFunc predict_batch;
    PrimitiveFunc predict_contrib;
    PrimitiveFunc current_iteration;
    PrimitiveFunc booster_create;
    PrimitiveFunc train;
    PrimitiveFunc predict;
    PrimitiveFunc save;
    PrimitiveFunc load;
    PrimitiveFunc eval;
    PrimitiveFunc num_trees;
    PrimitiveFunc feature_importance;
};

/// Keyed by runtime context, and kept only for a host that copies the
/// callables after the entrypoint returns (no copies_callables_on_register):
/// a later runtime at the same address (an actor VM that has since exited)
/// replaces it.
std::mutex g_bound_mutex;
std::unordered_map<const void*, std::unique_ptr<BoundPrimitives>> g_bound;

/// The runtime is captured by value: the host copies each callable when it
/// is registered and the batch in g_bound is then erased, so a pointer into
/// the batch would dangle (every lgbm primitive crashed on first call).
[[nodiscard]] PrimitiveFunc bind_to(const NativeRuntime runtime, PrimitiveResult (*fn)(PrimitiveArgs)) {
    return [runtime, fn](const PrimitiveArgs args) -> PrimitiveResult {
        const NativeRuntime* saved = t_runtime;
        t_runtime = &runtime;
        auto result = fn(args);
        t_runtime = saved;
        return result;
    };
}

[[nodiscard]] bool native_object_api_available(const EtaNativeApiV1* api) {
    if (api == nullptr || api->runtime_context == nullptr) return false;

    const bool has_alloc = ETA_NATIVE_API_V1_HAS_FIELD(api, alloc_native_object)
        && api->alloc_native_object != nullptr;
    const bool has_get = ETA_NATIVE_API_V1_HAS_FIELD(api, get_native_object)
        && api->get_native_object != nullptr;
    return has_alloc && has_get;
}

int register_one(const EtaNativeApiV1* api,
                 const char* name,
                 const std::uint32_t arity,
                 const std::uint8_t has_rest,
                 void* callable) {
    if (api == nullptr || api->register_primitive == nullptr) {
        return ETA_NATIVE_STATUS_ERROR;
    }
    return api->register_primitive(api->user_data, name, arity, has_rest, callable);
}

} // namespace

int register_lightgbm_primitives(const EtaNativeApiV1* api) {
    if (api == nullptr || api->register_primitive == nullptr) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (!native_object_api_available(api)) {
        if (api->report_error != nullptr) {
            api->report_error(
                api->user_data,
                "lgbm sidecar requires NativeObject API support");
        }
        return ETA_NATIVE_STATUS_ERROR;
    }

    auto* binding = static_cast<eta::native::SidecarRuntimeBindingV1*>(api->runtime_context);
    if (binding == nullptr || binding->intern_table == nullptr || binding->heap == nullptr) {
        if (api->report_error != nullptr) {
            api->report_error(
                api->user_data,
                "lgbm sidecar requires runtime heap and intern table support");
        }
        return ETA_NATIVE_STATUS_ERROR;
    }

    BoundPrimitives* bound = nullptr;
    {
        const std::lock_guard<std::mutex> guard(g_bound_mutex);
        auto batch = std::make_unique<BoundPrimitives>();
        batch->runtime.runtime_context = api->runtime_context;
        batch->runtime.alloc_native_object = api->alloc_native_object;
        batch->runtime.get_native_object = api->get_native_object;
        batch->runtime.intern_table = binding->intern_table;
        batch->runtime.heap = binding->heap;
        const NativeRuntime& runtime = batch->runtime;
        batch->dataset_from_list = bind_to(runtime, &primitive_dataset_from_list);
        batch->dataset_from_rows = bind_to(runtime, &primitive_dataset_from_rows);
        batch->dataset_set_group = bind_to(runtime, &primitive_dataset_set_group);
        batch->predict_batch = bind_to(runtime, &primitive_predict_batch);
        batch->predict_contrib = bind_to(runtime, &primitive_predict_contrib);
        batch->current_iteration = bind_to(runtime, &primitive_current_iteration);
        batch->booster_create = bind_to(runtime, &primitive_booster_create);
        batch->train = bind_to(runtime, &primitive_train);
        batch->predict = bind_to(runtime, &primitive_predict);
        batch->save = bind_to(runtime, &primitive_save);
        batch->load = bind_to(runtime, &primitive_load);
        batch->eval = bind_to(runtime, &primitive_eval);
        batch->num_trees = bind_to(runtime, &primitive_num_trees);
        batch->feature_importance = bind_to(runtime, &primitive_feature_importance);
        bound = batch.get();
        g_bound.insert_or_assign(api->runtime_context, std::move(batch));
    }

    if (register_one(
            api,
            "lgbm/dataset-from-list",
            2u,
            1u,
            static_cast<void*>(&bound->dataset_from_list))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(
            api,
            "lgbm/booster-create",
            1u,
            1u,
            static_cast<void*>(&bound->booster_create))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(api, "lgbm/train!", 2u, 0u, static_cast<void*>(&bound->train))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(api, "lgbm/predict", 1u, 1u, static_cast<void*>(&bound->predict))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(api, "lgbm/save", 2u, 0u, static_cast<void*>(&bound->save))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(api, "lgbm/load", 1u, 0u, static_cast<void*>(&bound->load))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(api, "lgbm/eval", 2u, 1u, static_cast<void*>(&bound->eval))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(api, "lgbm/num-trees", 1u, 0u, static_cast<void*>(&bound->num_trees))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(
            api,
            "lgbm/feature-importance",
            1u,
            0u,
            static_cast<void*>(&bound->feature_importance))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    struct Registration {
        const char* name;
        std::uint32_t arity;
        std::uint8_t has_rest;
        PrimitiveFunc* callable;
    };
    const std::array<Registration, 5> added{{
        {"lgbm/dataset-from-rows", 2u, 0u, &bound->dataset_from_rows},
        {"lgbm/dataset-set-group!", 2u, 0u, &bound->dataset_set_group},
        {"lgbm/predict-batch", 2u, 1u, &bound->predict_batch},
        {"lgbm/predict-contrib", 2u, 1u, &bound->predict_contrib},
        {"lgbm/current-iteration", 1u, 0u, &bound->current_iteration},
    }};
    for (const auto& r : added) {
        if (register_one(api, r.name, r.arity, r.has_rest, static_cast<void*>(r.callable))
            != ETA_NATIVE_STATUS_OK) {
            return ETA_NATIVE_STATUS_ERROR;
        }
    }

    if (ETA_NATIVE_API_V1_HAS_FIELD(api, copies_callables_on_register)
        && api->copies_callables_on_register != 0) {
        /// The host copied each callable as it was registered: keep nothing.
        const std::lock_guard<std::mutex> guard(g_bound_mutex);
        g_bound.erase(api->runtime_context);
    }
    return ETA_NATIVE_STATUS_OK;
}

} // namespace eta::lightgbm_sidecar
