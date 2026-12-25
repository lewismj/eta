#pragma once

/**
 * @file stats_extract.h
 * @brief Polymorphic numeric-sequence extraction for Eta stats primitives.
 *
 * Provides `to_eigen()`, which converts a list or vector of numbers into an
 * Eigen::VectorXd (std.linalg uses it),
 * and read_inputs(), which reads the data arguments of every std.stats
 * function (sequences, or a fact table with columns by name or index) and
 * the 'missing option.
 */

#include <cmath>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <Eigen/Dense>

#include <eta/runtime/error.h>
#include <eta/runtime/factory.h>
#include <eta/runtime/memory/heap.h>
#include <eta/runtime/memory/intern_table.h>
#include <eta/runtime/nanbox.h>
#include <eta/runtime/numeric_value.h>
#include <eta/runtime/types/fact_table.h>

namespace eta::runtime::stats {

using namespace eta::runtime::nanbox;
using namespace eta::runtime::memory::heap;
using namespace eta::runtime::error;
using eta::runtime::memory::intern::InternTable;

/**
 * Extract an Eigen::VectorXd from a list or vector of numbers.
 *
 * Returns a type-error with `who` context on failure.
 */
inline std::expected<Eigen::VectorXd, RuntimeError>
to_eigen(Heap& heap, LispVal val, const char* who) {
    if (val == Nil) {
        return Eigen::VectorXd{};
    }

    if (ops::is_boxed(val) && ops::tag(val) == Tag::HeapObject) {
        auto id = ops::payload(val);

        if (auto* vec = heap.try_get_as<ObjectKind::Vector, types::Vector>(id)) {
            Eigen::VectorXd result(static_cast<Eigen::Index>(vec->elements.size()));
            for (std::size_t i = 0; i < vec->elements.size(); ++i) {
                auto nv = classify_numeric(vec->elements[i], heap);
                if (!nv.is_valid())
                    return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                        std::string(who) + ": vector element at index "
                        + std::to_string(i) + " is not a number"}});
                result(static_cast<Eigen::Index>(i)) = nv.as_double();
            }
            return result;
        }

        if (auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(id)) {
            std::vector<double> buf;
            auto* cur_cons = cons;
            LispVal cur_tail = val;
            while (true) {
                auto nv = classify_numeric(cur_cons->car, heap);
                if (!nv.is_valid())
                    return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                        std::string(who) + ": list element is not a number"}});
                buf.push_back(nv.as_double());
                cur_tail = cur_cons->cdr;
                if (cur_tail == Nil) break;
                if (!ops::is_boxed(cur_tail) || ops::tag(cur_tail) != Tag::HeapObject)
                    return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                        std::string(who) + ": expected a proper list of numbers"}});
                cur_cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(cur_tail));
                if (!cur_cons)
                    return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                        std::string(who) + ": expected a proper list of numbers"}});
            }
            return Eigen::Map<Eigen::VectorXd>(buf.data(), static_cast<Eigen::Index>(buf.size()));
        }
    }

    return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
        std::string(who) + ": expected a list or vector of numbers"}});
}


/**
 * Data arguments of the std.stats functions
 *
 * Every function that takes data takes it in one of two forms:
 *
 *   (stats:mean xs)                    a list or vector of numbers
 *   (stats:mean ft 'price)             a fact table, then a column for each
 *                                      data argument: a name (symbol or
 *                                      string) or an index
 *
 * A function taking several series takes a list in their place:
 * (stats:cov-matrix (list xs ys)) or (stats:cov-matrix ft '(price volume)).
 * After the data and any numeric parameters comes the option
 * 'missing 'error | 'skip | 'pairwise.
 *
 * A value is missing when it is #f, NaN or not a number. Only live rows of a
 * table are read.
 */

/// What a function does with missing values.
enum class Missing : std::uint8_t {
    Error,      ///< the default: a missing value is an error
    Skip,       ///< leave it out (for aligned series, the whole row)
    Pairwise,   ///< covariances and correlations: each pair uses the rows both have
};

/// One data series, with its missing values marked.
struct Series {
    std::string name;                   ///< the column's name; empty for a sequence
    bool by_name{false};                ///< the caller named the column
    std::vector<double> values;         ///< NaN where missing
    std::vector<std::uint8_t> present;  ///< 1 where a number
};

/// A data argument: one series, or a list of them.
enum class Slot : std::uint8_t { One, Many };

/// The arguments of a data-taking function, read by read_inputs().
struct Inputs {
    types::FactTable* table{nullptr};
    std::vector<std::vector<Series>> slots;
    std::vector<LispVal> params;
    Missing missing{Missing::Error};

    [[nodiscard]] const Series& one(std::size_t slot) const { return slots[slot][0]; }
    /// Results are keyed by name when every column of the slot was given by name.
    [[nodiscard]] bool keyed(std::size_t slot) const {
        if (slots[slot].empty()) return false;
        for (const auto& s : slots[slot])
            if (!s.by_name) return false;
        return true;
    }
};

inline RuntimeError data_error(const std::string& msg) {
    return RuntimeError{VMError{RuntimeErrorCode::TypeError, msg}};
}

/// A present value, or nothing for #f, NaN and non-numbers.
inline std::optional<double> present_value(LispVal v, Heap& heap) {
    auto nv = classify_numeric(v, heap);
    if (!nv.is_valid()) return std::nullopt;
    const double d = nv.as_double();
    if (std::isnan(d)) return std::nullopt;
    return d;
}

inline void push_value(Series& s, LispVal v, Heap& heap) {
    auto d = present_value(v, heap);
    s.values.push_back(d.value_or(std::numeric_limits<double>::quiet_NaN()));
    s.present.push_back(d ? 1 : 0);
}

inline types::FactTable* as_fact_table(Heap& heap, LispVal v) {
    if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return nullptr;
    return heap.try_get_as<ObjectKind::FactTable, types::FactTable>(ops::payload(v));
}

/// The elements of a proper list, or nothing if `v` is not one.
inline std::optional<std::vector<LispVal>> list_elements(Heap& heap, LispVal v) {
    std::vector<LispVal> out;
    while (v != Nil) {
        if (!ops::is_boxed(v) || ops::tag(v) != Tag::HeapObject) return std::nullopt;
        auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(v));
        if (!cons) return std::nullopt;
        out.push_back(cons->car);
        v = cons->cdr;
    }
    return out;
}

/// A list or vector as a series.
inline std::expected<Series, RuntimeError> sequence_series(Heap& heap, LispVal v, const std::string& who) {
    Series s;
    if (ops::is_boxed(v) && ops::tag(v) == Tag::HeapObject) {
        if (auto* vec = heap.try_get_as<ObjectKind::Vector, types::Vector>(ops::payload(v))) {
            s.values.reserve(vec->elements.size());
            s.present.reserve(vec->elements.size());
            for (LispVal e : vec->elements) push_value(s, e, heap);
            return s;
        }
    }
    if (auto elements = list_elements(heap, v)) {
        for (LispVal e : *elements) push_value(s, e, heap);
        return s;
    }
    return std::unexpected(data_error(who + ": expected a list or vector of numbers, or a fact table and a column"));
}

inline std::string column_list(const types::FactTable& ft) {
    std::string out;
    for (const auto& n : ft.col_names) out += (out.empty() ? "" : ", ") + n;
    return out;
}

/// A column given by name (symbol or string) or index.
inline std::expected<std::size_t, RuntimeError>
column_index(const types::FactTable& ft, InternTable& intern, LispVal spec, const std::string& who, bool& by_name) {
    if (ops::is_boxed(spec) && (ops::tag(spec) == Tag::Symbol || ops::tag(spec) == Tag::String)) {
        auto name = intern.get_string(ops::payload(spec));
        if (name) {
            for (std::size_t i = 0; i < ft.col_names.size(); ++i) {
                if (ft.col_names[i] == *name) {
                    by_name = true;
                    return i;
                }
            }
        }
        return std::unexpected(data_error(who + ": no column " + std::string(name ? *name : "?")
            + "; the table's columns are " + column_list(ft)));
    }
    if (auto i = ops::decode<int64_t>(spec)) {
        if (*i >= 0 && static_cast<std::size_t>(*i) < ft.col_names.size()) {
            by_name = false;
            return static_cast<std::size_t>(*i);
        }
        return std::unexpected(data_error(who + ": column index " + std::to_string(*i)
            + " out of range; the table's columns are " + column_list(ft)));
    }
    return std::unexpected(data_error(who + ": a column is a name (symbol or string) or an index"));
}

/// The live rows of a column as a series.
inline std::expected<Series, RuntimeError>
column_series(const types::FactTable& ft, InternTable& intern, LispVal spec, Heap& heap, const std::string& who) {
    Series s;
    auto col = column_index(ft, intern, spec, who, s.by_name);
    if (!col) return std::unexpected(col.error());
    s.name = ft.col_names[*col];
    s.values.reserve(ft.live_count);
    s.present.reserve(ft.live_count);
    const auto& cells = ft.columns[*col];
    for (std::size_t r = 0; r < ft.row_count; ++r)
        if (ft.live_mask[r]) push_value(s, cells[r], heap);
    return s;
}

/// A list of series: columns of the table, or sequences without one.
inline std::expected<std::vector<Series>, RuntimeError>
series_list(Heap& heap, InternTable& intern, types::FactTable* table, LispVal spec, const std::string& who) {
    std::vector<Series> out;
    auto elements = list_elements(heap, spec);
    if (table && !elements) {
        /// One column given on its own.
        auto s = column_series(*table, intern, spec, heap, who);
        if (!s) return std::unexpected(s.error());
        out.push_back(std::move(*s));
        return out;
    }
    if (!elements || elements->empty())
        return std::unexpected(data_error(who + (table ? ": expected a list of columns" : ": expected a list of sequences")));
    for (LispVal e : *elements) {
        auto s = table ? column_series(*table, intern, e, heap, who) : sequence_series(heap, e, who);
        if (!s) return std::unexpected(s.error());
        out.push_back(std::move(*s));
    }
    return out;
}

/// The options after the data: nothing, or 'missing and a mode.
inline std::expected<Missing, RuntimeError>
read_missing(InternTable& intern, std::span<const LispVal> options, const std::string& who, bool allow_pairwise) {
    const std::string modes = allow_pairwise ? "'error, 'skip or 'pairwise" : "'error or 'skip";
    auto symbol_name = [&](LispVal v) -> std::string {
        if (!ops::is_boxed(v) || ops::tag(v) != Tag::Symbol) return {};
        auto s = intern.get_string(ops::payload(v));
        return s ? std::string(*s) : std::string{};
    };
    Missing missing = Missing::Error;
    for (std::size_t i = 0; i < options.size(); i += 2) {
        if (symbol_name(options[i]) != "missing" || i + 1 >= options.size())
            return std::unexpected(data_error(who + ": unexpected argument; the option is 'missing " + modes));
        const auto mode = symbol_name(options[i + 1]);
        if (mode == "error") missing = Missing::Error;
        else if (mode == "skip") missing = Missing::Skip;
        else if (mode == "pairwise" && allow_pairwise) missing = Missing::Pairwise;
        else return std::unexpected(data_error(who + ": 'missing is " + modes));
    }
    return missing;
}

/**
 * Read the arguments of a data-taking function: an optional fact table, one
 * argument per slot, `n_params` further arguments, then options.
 */
inline std::expected<Inputs, RuntimeError>
read_inputs(Heap& heap, InternTable& intern, std::span<const LispVal> args,
            std::span<const Slot> slots, std::size_t n_params, const std::string& who,
            bool allow_pairwise = false) {
    Inputs in;
    std::size_t i = 0;
    if (!args.empty() && (in.table = as_fact_table(heap, args[0]))) ++i;
    if (args.size() < i + slots.size() + n_params)
        return std::unexpected(data_error(who + ": too few arguments"));
    for (Slot slot : slots) {
        const LispVal spec = args[i++];
        if (slot == Slot::Many) {
            auto list = series_list(heap, intern, in.table, spec, who);
            if (!list) return std::unexpected(list.error());
            in.slots.push_back(std::move(*list));
        } else {
            auto s = in.table ? column_series(*in.table, intern, spec, heap, who) : sequence_series(heap, spec, who);
            if (!s) return std::unexpected(s.error());
            in.slots.push_back({std::move(*s)});
        }
    }
    in.params.assign(args.begin() + static_cast<std::ptrdiff_t>(i), args.begin() + static_cast<std::ptrdiff_t>(i + n_params));
    i += n_params;
    auto missing = read_missing(intern, args.subspan(i), who, allow_pairwise);
    if (!missing) return std::unexpected(missing.error());
    in.missing = *missing;
    return in;
}

inline RuntimeError missing_error(const std::string& who, const Series& s, std::size_t at) {
    return data_error(who + ": missing value (#f, NaN or not a number) at "
        + (s.name.empty() ? "position " : "row " ) + std::to_string(at)
        + (s.name.empty() ? "" : " of " + s.name) + "; pass 'missing 'skip to leave such values out");
}

/// One series as numbers, missing values handled by `missing`.
inline std::expected<Eigen::VectorXd, RuntimeError>
clean(const Series& s, Missing missing, const std::string& who) {
    std::vector<double> out;
    out.reserve(s.values.size());
    for (std::size_t r = 0; r < s.values.size(); ++r) {
        if (s.present[r]) out.push_back(s.values[r]);
        else if (missing == Missing::Error) return std::unexpected(missing_error(who, s, r));
    }
    return Eigen::Map<Eigen::VectorXd>(out.data(), static_cast<Eigen::Index>(out.size()));
}

/// Aligned series of one length as numbers; skipping leaves out a row missing in any.
inline std::expected<std::vector<Eigen::VectorXd>, RuntimeError>
clean_rows(std::span<const Series* const> series, Missing missing, const std::string& who) {
    std::vector<Eigen::VectorXd> out;
    if (series.empty()) return out;
    const std::size_t n = series[0]->values.size();
    for (const Series* s : series)
        if (s->values.size() != n)
            return std::unexpected(data_error(who + ": the series have different lengths ("
                + std::to_string(n) + " and " + std::to_string(s->values.size()) + ")"));
    std::vector<std::size_t> rows;
    rows.reserve(n);
    for (std::size_t r = 0; r < n; ++r) {
        bool all = true;
        for (const Series* s : series) {
            if (s->present[r]) continue;
            if (missing == Missing::Error) return std::unexpected(missing_error(who, *s, r));
            all = false;
        }
        if (all) rows.push_back(r);
    }
    for (const Series* s : series) {
        Eigen::VectorXd v(static_cast<Eigen::Index>(rows.size()));
        for (std::size_t k = 0; k < rows.size(); ++k) v(static_cast<Eigen::Index>(k)) = s->values[rows[k]];
        out.push_back(std::move(v));
    }
    return out;
}

/// Every series of a slot, aligned row by row.
inline std::expected<std::vector<Eigen::VectorXd>, RuntimeError>
clean_rows(const std::vector<Series>& series, Missing missing, const std::string& who) {
    std::vector<const Series*> ptrs;
    for (const auto& s : series) ptrs.push_back(&s);
    return clean_rows(std::span<const Series* const>(ptrs), missing, who);
}

/// The name of a series as a symbol, for keyed results.
inline std::expected<LispVal, RuntimeError> name_symbol(InternTable& intern, const std::string& name) {
    auto id = intern.intern(name);
    if (!id) return std::unexpected(data_error("stats: failed to intern " + name));
    return ops::box(Tag::Symbol, *id);
}

/// ((name . value) ...) from names and values of one length.
inline std::expected<LispVal, RuntimeError>
keyed_list(Heap& heap, InternTable& intern, const std::vector<std::string>& names, const std::vector<LispVal>& values) {
    auto roots = heap.make_external_root_frame();
    for (LispVal v : values) roots.push(v);
    LispVal result = Nil;
    for (std::size_t k = names.size(); k-- > 0;) {
        auto key = name_symbol(intern, names[k]);
        if (!key) return std::unexpected(key.error());
        auto pair = memory::factory::make_cons(heap, *key, values[k]);
        if (!pair) return std::unexpected(pair.error());
        roots.push(*pair);
        auto cell = memory::factory::make_cons(heap, *pair, result);
        if (!cell) return std::unexpected(cell.error());
        result = *cell;
        roots.push(result);
    }
    return result;
}

/// The names of a slot's series.
inline std::vector<std::string> names_of(const std::vector<Series>& series) {
    std::vector<std::string> out;
    for (const auto& s : series) out.push_back(s.name);
    return out;
}

} ///< namespace eta::runtime::stats

