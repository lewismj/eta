#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "eta/runtime/core_primitives_internal.h"
#include "eta/runtime/primitives/core_primitives_stats_helpers.h"
#include "eta/runtime/factory.h"
#include "eta/runtime/numeric_value.h"
#include "eta/runtime/overflow.h"
#include "eta/runtime/stats_extract.h"
#include "eta/runtime/stats_math.h"
#include "eta/runtime/types/logic_var.h"
#include "eta/runtime/types/regex.h"

namespace eta::runtime {

namespace {

constexpr stats::Slot one_slot[] = {stats::Slot::One};
constexpr stats::Slot two_slots[] = {stats::Slot::One, stats::Slot::One};

/// The one series of a function and its `n_params` parameters, missing values handled.
std::expected<std::pair<Eigen::VectorXd, std::vector<LispVal>>, RuntimeError>
one_series(const PrimitiveRuntime& rt, std::span<const LispVal> args, std::size_t n_params, const std::string& who) {
    auto in = stats::read_inputs(rt.heap(), rt.intern_table(), args, one_slot, n_params, who);
    if (!in) return std::unexpected(in.error());
    auto xs = stats::clean(in->one(0), in->missing, who);
    if (!xs) return std::unexpected(xs.error());
    return std::pair{std::move(*xs), std::move(in->params)};
}

/// Two series aligned row by row; skipping leaves out a row missing in either.
std::expected<std::vector<Eigen::VectorXd>, RuntimeError>
aligned_pair(const PrimitiveRuntime& rt, std::span<const LispVal> args, const std::string& who, bool allow_pairwise) {
    auto in = stats::read_inputs(rt.heap(), rt.intern_table(), args, two_slots, 0, who, allow_pairwise);
    if (!in) return std::unexpected(in.error());
    const stats::Series* both[] = {&in->one(0), &in->one(1)};
    return stats::clean_rows(std::span<const stats::Series* const>(both), in->missing, who);
}

std::expected<double, RuntimeError> number_param(LispVal v, Heap& heap, const std::string& who, const char* what) {
    auto n = classify_numeric(v, heap);
    if (!n.is_valid()) return std::unexpected(stats::data_error(who + ": " + what + " must be a number"));
    return n.as_double();
}

std::expected<LispVal, RuntimeError> flonum_list(Heap& heap, std::initializer_list<double> xs) {
    auto roots = heap.make_external_root_frame();
    LispVal result = Nil;
    for (auto it = std::rbegin(xs); it != std::rend(xs); ++it) {
        auto cell = make_cons(heap, *make_flonum(*it), result);
        if (!cell) return std::unexpected(cell.error());
        result = *cell;
        roots.push(result);
    }
    return result;
}

/// A statistic of one group for stats:aggregate; nothing when the group has too few values.
std::optional<double> group_statistic(const std::string& op, std::vector<double> xs) {
    const auto n = xs.size();
    const Eigen::Map<const Eigen::VectorXd> v(xs.data(), static_cast<Eigen::Index>(n));
    if (op == "sum") return v.sum();
    if (n == 0) return std::nullopt;
    if (op == "mean") return stats::mean(v);
    if (op == "min") return v.minCoeff();
    if (op == "max") return v.maxCoeff();
    if (op == "median") return stats::percentile(Eigen::VectorXd(v), 0.5);
    if (n < 2) return std::nullopt;
    if (op == "variance") return stats::variance(v);
    if (op == "stddev") return stats::stddev(v);
    if (op == "sem") return stats::sem(v);
    return std::nullopt;
}

} // namespace

void PrimReg::register_stats() {
    const auto rt = this->rt;
    using Args = PrimReg::Args;
    auto& env = this->env;
    auto& heap = this->heap;
    auto& intern_table = this->intern_table;

    using detail::core_primitives_stats::get_fact_table;
    using detail::core_primitives_stats::group_count_rows;
    using detail::core_primitives_stats::list_to_vector;
    using detail::core_primitives_stats::row_ids_to_list;

    /// Fact-table builtins

    /// fact-table predicates
    auto fact_table_predicate = [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        if (ops::is_boxed(args[0]) && ops::tag(args[0]) == Tag::HeapObject) {
            if (heap.try_get_as<ObjectKind::FactTable, types::FactTable>(ops::payload(args[0])))
                return True;
        }
        return False;
    };
    env.register_builtin("%fact-table?", 1, false, fact_table_predicate);
    env.register_builtin("fact-table?", 1, false, fact_table_predicate);

    ///   col-name-list is an Eta list of symbols or strings.
    env.register_builtin("%make-fact-table", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        /// Walk the Eta list and collect column names
        std::vector<std::string> names;
        LispVal cur = args[0];
        while (cur != Nil) {
            if (!ops::is_boxed(cur) || ops::tag(cur) != Tag::HeapObject)
                return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%make-fact-table: expected a list of column names"}});
            auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(cur));
            if (!cons)
                return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%make-fact-table: expected a list of column names"}});
            LispVal name_val = cons->car;
            if (ops::is_boxed(name_val) && ops::tag(name_val) == Tag::Symbol) {
                auto sv = intern_table.get_string(ops::payload(name_val));
                names.push_back(sv ? std::string(*sv) : "?");
            } else if (ops::is_boxed(name_val) && ops::tag(name_val) == Tag::String) {
                auto sv = intern_table.get_string(ops::payload(name_val));
                names.push_back(sv ? std::string(*sv) : "?");
            } else {
                return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%make-fact-table: column name must be a symbol or string"}});
            }
            cur = cons->cdr;
        }
        if (names.empty())
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%make-fact-table: need at least one column"}});
        return make_fact_table(heap, std::move(names));
    });

    env.register_builtin("%fact-table-insert!", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-insert!");
        if (!ft_res) return std::unexpected(ft_res.error());
        auto row_res = list_to_vector(args[1], heap, "%fact-table-insert!: second arg");
        if (!row_res) return std::unexpected(row_res.error());
        if (!(*ft_res)->add_row(*row_res))
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%fact-table-insert!: row arity mismatch"}});
        return True;
    });

    /**
     * Clause insert path.
     * (table row-list rule-or-false ground?)
     */
    env.register_builtin("%fact-table-insert-clause!", 4, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            auto ft_res = get_fact_table(args[0], heap, "%fact-table-insert-clause!");
            if (!ft_res) return std::unexpected(ft_res.error());
            auto row_res = list_to_vector(args[1], heap, "%fact-table-insert-clause!: second arg");
            if (!row_res) return std::unexpected(row_res.error());
            if (args[3] != True && args[3] != False) {
                return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                    "%fact-table-insert-clause!: fourth arg must be #t or #f (ground?)"}});
            }
            const bool is_ground = (args[3] == True);
            if (!(*ft_res)->add_row(*row_res, args[2], is_ground))
                return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                    "%fact-table-insert-clause!: row arity mismatch"}});
            return True;
        });

    env.register_builtin("%fact-table-delete-row!", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-delete-row!");
        if (!ft_res) return std::unexpected(ft_res.error());
        auto row_opt = ops::decode<int64_t>(args[1]);
        if (!row_opt)
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%fact-table-delete-row!: row index must be a fixnum"}});
        if (*row_opt < 0) return False;
        return (*ft_res)->delete_row(static_cast<std::size_t>(*row_opt)) ? True : False;
    });

    env.register_builtin("%fact-table-row-live?", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-row-live?");
        if (!ft_res) return std::unexpected(ft_res.error());
        auto row_opt = ops::decode<int64_t>(args[1]);
        if (!row_opt)
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%fact-table-row-live?: row index must be a fixnum"}});
        if (*row_opt < 0) return False;
        return (*ft_res)->is_live_row(static_cast<std::size_t>(*row_opt)) ? True : False;
    });

    env.register_builtin("%fact-table-row-ground?", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-row-ground?");
        if (!ft_res) return std::unexpected(ft_res.error());
        auto row_opt = ops::decode<int64_t>(args[1]);
        if (!row_opt)
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%fact-table-row-ground?: row index must be a fixnum"}});
        if (*row_opt < 0) return False;
        return (*ft_res)->is_ground_row(static_cast<std::size_t>(*row_opt)) ? True : False;
    });

    env.register_builtin("%fact-table-row-rule", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-row-rule");
        if (!ft_res) return std::unexpected(ft_res.error());
        auto row_opt = ops::decode<int64_t>(args[1]);
        if (!row_opt)
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%fact-table-row-rule: row index must be a fixnum"}});
        if (*row_opt < 0) return False;
        return (*ft_res)->get_rule(static_cast<std::size_t>(*row_opt));
    });

    env.register_builtin("%fact-table-set-predicate!", 3, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            auto ft_res = get_fact_table(args[0], heap, "%fact-table-set-predicate!");
            if (!ft_res) return std::unexpected(ft_res.error());
            if (!ops::is_boxed(args[1]) || ops::tag(args[1]) != Tag::Symbol)
                return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                    "%fact-table-set-predicate!: second arg must be a symbol functor"}});
            auto arity_opt = ops::decode<int64_t>(args[2]);
            if (!arity_opt || *arity_opt < 0 || *arity_opt > 255)
                return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                    "%fact-table-set-predicate!: third arg must be a fixnum in [0,255]"}});
            (*ft_res)->set_predicate_header(
                static_cast<std::uint64_t>(ops::payload(args[1])),
                static_cast<std::uint8_t>(*arity_opt));
            return True;
        });

    env.register_builtin("%fact-table-predicate", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-predicate");
        if (!ft_res) return std::unexpected(ft_res.error());
        const auto& ft = **ft_res;
        if (!ft.predicate_functor.has_value()) return False;
        const LispVal sym = ops::box(Tag::Symbol, *ft.predicate_functor);
        auto ar = ops::encode(static_cast<int64_t>(ft.predicate_arity));
        if (!ar) return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%fact-table-predicate: arity encoding failed"}});
        auto roots = heap.make_external_root_frame();
        auto tail = make_cons(heap, *ar, Nil);
        if (!tail) return std::unexpected(tail.error());
        roots.push(*tail);
        auto head = make_cons(heap, sym, *tail);
        if (!head) return std::unexpected(head.error());
        return *head;
    });

    env.register_builtin("%fact-table-build-index!", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-build-index!");
        if (!ft_res) return std::unexpected(ft_res.error());
        auto col_opt = ops::decode<int64_t>(args[1]);
        if (!col_opt)
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%fact-table-build-index!: column index must be a fixnum"}});
        (*ft_res)->build_index(static_cast<std::size_t>(*col_opt));
        return True;
    });

    env.register_builtin("%fact-table-query", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-query");
        if (!ft_res) return std::unexpected(ft_res.error());
        auto col_opt = ops::decode<int64_t>(args[1]);
        if (!col_opt)
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%fact-table-query: column index must be a fixnum"}});
        auto rows = (*ft_res)->query(static_cast<std::size_t>(*col_opt), args[2]);
        return row_ids_to_list(rows, heap, "%fact-table-query");
    });

    /**
     * (%fact-table-group-count table group-col-idx)
     *
     * Returns an alist of dotted pairs: ((key . count) ...).
     */
    env.register_builtin("%fact-table-group-count", 2, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            auto ft_res = get_fact_table(args[0], heap, "%fact-table-group-count");
            if (!ft_res) return std::unexpected(ft_res.error());
            auto col_opt = ops::decode<int64_t>(args[1]);
            if (!col_opt)
                return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                    "%fact-table-group-count: column index must be a fixnum"}});

            auto grouped = group_count_rows(**ft_res, static_cast<std::size_t>(*col_opt));

            auto roots = heap.make_external_root_frame();
            LispVal result = Nil;
            roots.push(result);

            for (auto it = grouped.rbegin(); it != grouped.rend(); ++it) {
                if (it->second > static_cast<std::size_t>(std::numeric_limits<int64_t>::max())) {
                    return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                        "%fact-table-group-count: group count too large"}});
                }

                auto count_val = make_fixnum(heap, static_cast<int64_t>(it->second));
                if (!count_val) return std::unexpected(count_val.error());
                roots.push(*count_val);

                auto pair_val = make_cons(heap, it->first, *count_val);
                if (!pair_val) return std::unexpected(pair_val.error());
                roots.push(*pair_val);

                auto cell = make_cons(heap, *pair_val, result);
                if (!cell) return std::unexpected(cell.error());
                result = *cell;
                roots.push(result);
            }

            return result;
        });

    /**
     * (%fact-table-group-sum table group-col-idx value-col-idx)
     *
     * Returns an alist of dotted pairs: ((key . sum) ...). The sum preserves
     * fixnum accumulation until overflow or flonum input forces promotion.
     */
    env.register_builtin("%fact-table-group-sum", 3, false,
        [rt](Args args) -> std::expected<LispVal, RuntimeError> {
            [[maybe_unused]] auto& heap = rt.heap();
            auto ft_res = get_fact_table(args[0], heap, "%fact-table-group-sum");
            if (!ft_res) return std::unexpected(ft_res.error());
            auto group_col_opt = ops::decode<int64_t>(args[1]);
            if (!group_col_opt)
                return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                    "%fact-table-group-sum: group column index must be a fixnum"}});
            auto value_col_opt = ops::decode<int64_t>(args[2]);
            if (!value_col_opt)
                return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                    "%fact-table-group-sum: value column index must be a fixnum"}});

            const auto group_col = static_cast<std::size_t>(*group_col_opt);
            const auto value_col = static_cast<std::size_t>(*value_col_opt);
            auto& ft = **ft_res;
            if (group_col >= ft.columns.size() || value_col >= ft.columns.size()) return Nil;

            struct SumState {
                bool use_float{false};
                int64_t isum{0};
                double fsum{0.0};
            };

            std::unordered_map<LispVal, std::size_t> slot_by_key;
            slot_by_key.reserve(ft.live_count);

            std::vector<LispVal> keys;
            std::vector<SumState> sums;
            keys.reserve(ft.live_count);
            sums.reserve(ft.live_count);

            const auto& group_values = ft.columns[group_col];
            const auto& sum_values = ft.columns[value_col];
            for (std::size_t r = 0; r < ft.row_count; ++r) {
                if (ft.live_mask[r] == 0) continue;

                LispVal key = group_values[r];
                auto n = classify_numeric(sum_values[r], heap);
                if (!n.is_valid()) {
                    return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                        "%fact-table-group-sum: value column contains non-numeric data"}});
                }

                auto [it, inserted] = slot_by_key.emplace(key, sums.size());
                if (inserted) {
                    keys.push_back(key);
                    SumState st;
                    st.use_float = n.is_flonum();
                    if (st.use_float) {
                        st.fsum = n.as_double();
                    } else {
                        st.isum = n.int_val;
                    }
                    sums.push_back(st);
                    continue;
                }

                auto& st = sums[it->second];
                if (n.is_flonum() || st.use_float) {
                    if (!st.use_float) {
                        st.fsum = static_cast<double>(st.isum);
                        st.use_float = true;
                    }
                    st.fsum += n.as_double();
                } else {
                    int64_t next = 0;
                    if (detail::add_overflow(st.isum, n.int_val, &next)) {
                        st.use_float = true;
                        st.fsum = static_cast<double>(st.isum) + static_cast<double>(n.int_val);
                    } else {
                        st.isum = next;
                    }
                }
            }

            auto roots = heap.make_external_root_frame();
            LispVal result = Nil;
            roots.push(result);

            for (std::size_t i = keys.size(); i > 0; --i) {
                const std::size_t idx = i - 1;

                std::expected<LispVal, RuntimeError> sum_val =
                    sums[idx].use_float
                        ? make_flonum(sums[idx].fsum)
                        : make_fixnum(heap, sums[idx].isum);
                if (!sum_val) return std::unexpected(sum_val.error());
                roots.push(*sum_val);

                auto pair_val = make_cons(heap, keys[idx], *sum_val);
                if (!pair_val) return std::unexpected(pair_val.error());
                roots.push(*pair_val);

                auto cell = make_cons(heap, *pair_val, result);
                if (!cell) return std::unexpected(cell.error());
                result = *cell;
                roots.push(result);
            }

            return result;
        });

    env.register_builtin("%fact-table-live-row-ids", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-live-row-ids");
        if (!ft_res) return std::unexpected(ft_res.error());
        return row_ids_to_list((*ft_res)->live_rows(), heap, "%fact-table-live-row-ids");
    });

    env.register_builtin("%fact-table-ref", 3, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-ref");
        if (!ft_res) return std::unexpected(ft_res.error());
        auto row_opt = ops::decode<int64_t>(args[1]);
        auto col_opt = ops::decode<int64_t>(args[2]);
        if (!row_opt || !col_opt)
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%fact-table-ref: indices must be fixnums"}});
        if (*row_opt < 0 || *col_opt < 0) return Nil;
        return (*ft_res)->get_cell(static_cast<std::size_t>(*row_opt), static_cast<std::size_t>(*col_opt));
    });

    env.register_builtin("%fact-table-row-count", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-row-count");
        if (!ft_res) return std::unexpected(ft_res.error());
        return ops::encode(static_cast<int64_t>((*ft_res)->active_row_count()));
    });

    /**
     * (%fact-table-column-names table)
     *
     * Returns the declared column names as a list of symbols.
     */
    env.register_builtin("%fact-table-column-names", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        [[maybe_unused]] auto& intern_table = rt.intern_table();
        auto ft_res = get_fact_table(args[0], heap, "%fact-table-column-names");
        if (!ft_res) return std::unexpected(ft_res.error());

        auto roots = heap.make_external_root_frame();
        LispVal result = Nil;
        roots.push(result);

        const auto& names = (*ft_res)->col_names;
        for (auto it = names.rbegin(); it != names.rend(); ++it) {
            auto sid = intern_table.intern(*it);
            if (!sid) {
                return std::unexpected(RuntimeError{VMError{
                    RuntimeErrorCode::TypeError,
                    "%fact-table-column-names: intern failed"}});
            }
            const LispVal sym = ops::box(Tag::Symbol, *sid);

            auto cell = make_cons(heap, sym, result);
            if (!cell) return std::unexpected(cell.error());
            result = *cell;
            roots.push(result);
        }
        return result;
    });

    /**
     * (term-hash term depth)
     *
     * Computes a depth-limited structural hash used by relation
     * indexing/tabling helpers. Cycles are handled by depth truncation.
     */
    auto mix_hash = [](std::uint64_t seed, std::uint64_t value) -> std::uint64_t {
        constexpr std::uint64_t kMul = 0x9E3779B97F4A7C15ULL;
        seed ^= value + kMul + (seed << 6) + (seed >> 2);
        return seed;
    };

    auto term_hash_impl = [rt, mix_hash](auto&& self, LispVal v, int depth) -> std::uint64_t {
        [[maybe_unused]] auto& heap = rt.heap();
        if (depth <= 0) {
            return mix_hash(0x6A09E667F3BCC909ULL, static_cast<std::uint64_t>(v));
        }

        if (v == Nil)   return 0xA54FF53A5F1D36F1ULL;
        if (v == True)  return 0x510E527FADE682D1ULL;
        if (v == False) return 0x9B05688C2B3E6C1FULL;

        if (!ops::is_boxed(v)) {
            return mix_hash(0x1F83D9ABFB41BD6BULL, static_cast<std::uint64_t>(v));
        }

        const Tag t = ops::tag(v);
        std::uint64_t h = mix_hash(0x5BE0CD19137E2179ULL, static_cast<std::uint64_t>(t));

        if (t == Tag::Fixnum) {
            auto x = ops::decode<int64_t>(v).value_or(0);
            return mix_hash(h, static_cast<std::uint64_t>(x));
        }
        if (t == Tag::Char) {
            auto x = ops::decode<char32_t>(v).value_or(U'\0');
            return mix_hash(h, static_cast<std::uint64_t>(x));
        }
        if (t == Tag::String || t == Tag::Symbol || t == Tag::TapeRef) {
            return mix_hash(h, static_cast<std::uint64_t>(ops::payload(v)));
        }
        if (t != Tag::HeapObject) {
            return mix_hash(h, static_cast<std::uint64_t>(ops::payload(v)));
        }

        const auto id = ops::payload(v);

        auto num = classify_numeric(v, heap);
        if (num.is_fixnum()) return mix_hash(h, static_cast<std::uint64_t>(num.int_val));
        if (num.is_flonum()) return mix_hash(h, static_cast<std::uint64_t>(std::bit_cast<std::uint64_t>(num.float_val)));

        if (auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(id)) {
            h = mix_hash(h, 0xC1059ED8U);
            h = mix_hash(h, self(self, cons->car, depth - 1));
            h = mix_hash(h, self(self, cons->cdr, depth - 1));
            return h;
        }
        if (auto* vec = heap.try_get_as<ObjectKind::Vector, types::Vector>(id)) {
            h = mix_hash(h, 0x1EAFBEEF);
            h = mix_hash(h, static_cast<std::uint64_t>(vec->elements.size()));
            for (auto e : vec->elements) h = mix_hash(h, self(self, e, depth - 1));
            return h;
        }
        if (auto* ct = heap.try_get_as<ObjectKind::CompoundTerm, types::CompoundTerm>(id)) {
            h = mix_hash(h, 0xCCAA5511U);
            h = mix_hash(h, self(self, ct->functor, depth - 1));
            h = mix_hash(h, static_cast<std::uint64_t>(ct->args.size()));
            for (auto a : ct->args) h = mix_hash(h, self(self, a, depth - 1));
            return h;
        }
        if (auto* lv = heap.try_get_as<ObjectKind::LogicVar, types::LogicVar>(id)) {
            h = mix_hash(h, 0xBADC0DEULL);
            if (lv->binding.has_value())
                return mix_hash(h, self(self, *lv->binding, depth - 1));
            return mix_hash(h, static_cast<std::uint64_t>(id));
        }
        if (auto* ft = heap.try_get_as<ObjectKind::FactTable, types::FactTable>(id)) {
            h = mix_hash(h, 0xFA17AB1EULL);
            h = mix_hash(h, static_cast<std::uint64_t>(ft->active_row_count()));
            h = mix_hash(h, static_cast<std::uint64_t>(ft->col_names.size()));
            if (ft->predicate_functor.has_value()) {
                h = mix_hash(h, *ft->predicate_functor);
                h = mix_hash(h, static_cast<std::uint64_t>(ft->predicate_arity));
            }
            return h;
        }
        if (auto* rx = heap.try_get_as<ObjectKind::Regex, types::Regex>(id)) {
            h = mix_hash(h, 0x9E97A8B1ULL);
            h = mix_hash(h, std::hash<std::string>{}(rx->pattern));
            h = mix_hash(h, static_cast<std::uint64_t>(rx->flags));
            return h;
        }
        return mix_hash(h, static_cast<std::uint64_t>(id));
    };

    env.register_builtin("term-hash", 2, false, [rt, term_hash_impl](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto depth_opt = ops::decode<int64_t>(args[1]);
        if (!depth_opt || *depth_opt < 0)
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                "term-hash: second arg must be a non-negative fixnum depth"}});
        auto h = term_hash_impl(term_hash_impl, args[0], static_cast<int>(*depth_opt));
        constexpr std::uint64_t kMask = (1ULL << 46) - 1ULL; ///< always fixnum-encodable.
        const auto narrowed = static_cast<int64_t>(h & kMask);
        auto enc = ops::encode(narrowed);
        if (enc) return *enc;
        return make_fixnum(heap, narrowed);
    });

    /**
     * (term-variant-hash term depth)
     *
     * Like `term-hash`, but unbound logic variables are normalized by first
     * occurrence order rather than by raw object id.  This gives stable keys
     * across alpha-renamed call patterns, which is required by tabling.
     */
    auto term_variant_hash_impl =
        [rt, mix_hash](auto&& self, LispVal v, int depth,
                          std::unordered_map<memory::heap::ObjectId, std::uint64_t>& lvar_slots,
                          std::uint64_t& next_lvar_slot) -> std::uint64_t {
            [[maybe_unused]] auto& heap = rt.heap();
            if (depth <= 0) {
                return mix_hash(0x6A09E667F3BCC909ULL, static_cast<std::uint64_t>(v));
            }

            if (v == Nil)   return 0xA54FF53A5F1D36F1ULL;
            if (v == True)  return 0x510E527FADE682D1ULL;
            if (v == False) return 0x9B05688C2B3E6C1FULL;

            if (!ops::is_boxed(v)) {
                return mix_hash(0x1F83D9ABFB41BD6BULL, static_cast<std::uint64_t>(v));
            }

            const Tag t = ops::tag(v);
            std::uint64_t h = mix_hash(0x5BE0CD19137E2179ULL, static_cast<std::uint64_t>(t));

            if (t == Tag::Fixnum) {
                auto x = ops::decode<int64_t>(v).value_or(0);
                return mix_hash(h, static_cast<std::uint64_t>(x));
            }
            if (t == Tag::Char) {
                auto x = ops::decode<char32_t>(v).value_or(U'\0');
                return mix_hash(h, static_cast<std::uint64_t>(x));
            }
            if (t == Tag::String || t == Tag::Symbol || t == Tag::TapeRef) {
                return mix_hash(h, static_cast<std::uint64_t>(ops::payload(v)));
            }
            if (t != Tag::HeapObject) {
                return mix_hash(h, static_cast<std::uint64_t>(ops::payload(v)));
            }

            const auto id = static_cast<memory::heap::ObjectId>(ops::payload(v));

            auto num = classify_numeric(v, heap);
            if (num.is_fixnum()) return mix_hash(h, static_cast<std::uint64_t>(num.int_val));
            if (num.is_flonum()) return mix_hash(h, static_cast<std::uint64_t>(std::bit_cast<std::uint64_t>(num.float_val)));

            if (auto* cons = heap.try_get_as<ObjectKind::Cons, types::Cons>(id)) {
                h = mix_hash(h, 0xC1059ED8U);
                h = mix_hash(h, self(self, cons->car, depth - 1, lvar_slots, next_lvar_slot));
                h = mix_hash(h, self(self, cons->cdr, depth - 1, lvar_slots, next_lvar_slot));
                return h;
            }
            if (auto* vec = heap.try_get_as<ObjectKind::Vector, types::Vector>(id)) {
                h = mix_hash(h, 0x1EAFBEEF);
                h = mix_hash(h, static_cast<std::uint64_t>(vec->elements.size()));
                for (auto e : vec->elements)
                    h = mix_hash(h, self(self, e, depth - 1, lvar_slots, next_lvar_slot));
                return h;
            }
            if (auto* ct = heap.try_get_as<ObjectKind::CompoundTerm, types::CompoundTerm>(id)) {
                h = mix_hash(h, 0xCCAA5511U);
                h = mix_hash(h, self(self, ct->functor, depth - 1, lvar_slots, next_lvar_slot));
                h = mix_hash(h, static_cast<std::uint64_t>(ct->args.size()));
                for (auto a : ct->args)
                    h = mix_hash(h, self(self, a, depth - 1, lvar_slots, next_lvar_slot));
                return h;
            }
            if (auto* lv = heap.try_get_as<ObjectKind::LogicVar, types::LogicVar>(id)) {
                h = mix_hash(h, 0xBADC0DEULL);
                if (lv->binding.has_value()) {
                    return mix_hash(h, self(self, *lv->binding, depth - 1, lvar_slots, next_lvar_slot));
                }
                auto it = lvar_slots.find(id);
                if (it == lvar_slots.end()) {
                    it = lvar_slots.emplace(id, next_lvar_slot++).first;
                }
                return mix_hash(h, it->second);
            }
            if (auto* ft = heap.try_get_as<ObjectKind::FactTable, types::FactTable>(id)) {
                h = mix_hash(h, 0xFA17AB1EULL);
                h = mix_hash(h, static_cast<std::uint64_t>(ft->active_row_count()));
                h = mix_hash(h, static_cast<std::uint64_t>(ft->col_names.size()));
                if (ft->predicate_functor.has_value()) {
                    h = mix_hash(h, *ft->predicate_functor);
                    h = mix_hash(h, static_cast<std::uint64_t>(ft->predicate_arity));
                }
                return h;
            }
            if (auto* rx = heap.try_get_as<ObjectKind::Regex, types::Regex>(id)) {
                h = mix_hash(h, 0x9E97A8B1ULL);
                h = mix_hash(h, std::hash<std::string>{}(rx->pattern));
                h = mix_hash(h, static_cast<std::uint64_t>(rx->flags));
                return h;
            }
            return mix_hash(h, static_cast<std::uint64_t>(id));
        };

    env.register_builtin("term-variant-hash", 2, false, [rt, term_variant_hash_impl](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto depth_opt = ops::decode<int64_t>(args[1]);
        if (!depth_opt || *depth_opt < 0)
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError,
                "term-variant-hash: second arg must be a non-negative fixnum depth"}});
        std::unordered_map<memory::heap::ObjectId, std::uint64_t> lvar_slots;
        lvar_slots.reserve(32);
        std::uint64_t next_lvar_slot = 1;
        auto h = term_variant_hash_impl(
            term_variant_hash_impl, args[0], static_cast<int>(*depth_opt), lvar_slots, next_lvar_slot);
        constexpr std::uint64_t kMask = (1ULL << 46) - 1ULL; ///< always fixnum-encodable.
        const auto narrowed = static_cast<int64_t>(h & kMask);
        auto enc = ops::encode(narrowed);
        if (enc) return *enc;
        return make_fixnum(heap, narrowed);
    });

    /**
     * Statistics builtins (stats_math.h + stats_extract.h)
     *
     * Each reads its data with stats::read_inputs: a list or vector, or a
     * fact table and a column (by name or index) for each data argument,
     * then the option 'missing 'error | 'skip (| 'pairwise).
     */

    /// (%stats-<name> data . options): one number from one series of at least `min_n` values.
    auto def_one = [&env, rt](const char* name, const char* who, std::size_t min_n,
                              double (*statistic)(const Eigen::Ref<const Eigen::VectorXd>&)) {
        env.register_builtin(name, 1, true, [rt, who, min_n, statistic](Args args) -> std::expected<LispVal, RuntimeError> {
            auto xs = one_series(rt, args, 0, who);
            if (!xs) return std::unexpected(xs.error());
            if (static_cast<std::size_t>(xs->first.size()) < min_n)
                return std::unexpected(stats::data_error(std::string(who) + ": need at least "
                    + std::to_string(min_n) + " values"));
            if (xs->first.size() == 0) return make_flonum(0.0);
            return make_flonum(statistic(xs->first));
        });
    };
    def_one("%stats-mean", "stats:mean", 0, [](const Eigen::Ref<const Eigen::VectorXd>& x) { return stats::mean(x); });
    def_one("%stats-variance", "stats:variance", 2, [](const Eigen::Ref<const Eigen::VectorXd>& x) { return stats::variance(x); });
    def_one("%stats-stddev", "stats:stddev", 2, [](const Eigen::Ref<const Eigen::VectorXd>& x) { return stats::stddev(x); });
    def_one("%stats-sem", "stats:sem", 2, [](const Eigen::Ref<const Eigen::VectorXd>& x) { return stats::sem(x); });

    /// (%stats-count data . options): how many values, after missing values are handled.
    env.register_builtin("%stats-count", 1, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto xs = one_series(rt, args, 0, "stats:count");
        if (!xs) return std::unexpected(xs.error());
        return make_fixnum(rt.heap(), static_cast<int64_t>(xs->first.size()));
    });

    env.register_builtin("%stats-percentile", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto xs = one_series(rt, args, 1, "stats:percentile");
        if (!xs) return std::unexpected(xs.error());
        auto p = number_param(xs->second[0], rt.heap(), "stats:percentile", "p");
        if (!p) return std::unexpected(p.error());
        return make_flonum(stats::percentile(std::move(xs->first), *p));
    });

    /// (%stats-covariance x y . options) and (%stats-correlation x y . options): aligned rows.
    auto def_pair = [&env, rt](const char* name, const char* who, const char* need,
                               std::optional<double> (*statistic)(const Eigen::Ref<const Eigen::VectorXd>&,
                                                                  const Eigen::Ref<const Eigen::VectorXd>&)) {
        env.register_builtin(name, 2, true, [rt, who, need, statistic](Args args) -> std::expected<LispVal, RuntimeError> {
            auto xy = aligned_pair(rt, args, who, /*allow_pairwise=*/true);
            if (!xy) return std::unexpected(xy.error());
            auto r = statistic((*xy)[0], (*xy)[1]);
            if (!r) return std::unexpected(stats::data_error(std::string(who) + ": " + need));
            return make_flonum(*r);
        });
    };
    def_pair("%stats-covariance", "stats:covariance", "need at least 2 rows",
             [](const Eigen::Ref<const Eigen::VectorXd>& x, const Eigen::Ref<const Eigen::VectorXd>& y) { return stats::covariance(x, y); });
    def_pair("%stats-correlation", "stats:correlation", "need at least 2 rows, and neither series constant",
             [](const Eigen::Ref<const Eigen::VectorXd>& x, const Eigen::Ref<const Eigen::VectorXd>& y) { return stats::correlation(x, y); });

    env.register_builtin("%stats-t-cdf", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto tv = classify_numeric(args[0], heap);
        auto dv = classify_numeric(args[1], heap);
        if (!tv.is_valid() || !dv.is_valid())
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%stats-t-cdf: arguments must be numbers"}});
        return make_flonum(stats::t_cdf(tv.as_double(), dv.as_double()));
    });

    env.register_builtin("%stats-t-quantile", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto pv = classify_numeric(args[0], heap);
        auto dv = classify_numeric(args[1], heap);
        if (!pv.is_valid() || !dv.is_valid())
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%stats-t-quantile: arguments must be numbers"}});
        return make_flonum(stats::t_quantile(pv.as_double(), dv.as_double()));
    });

    env.register_builtin("%stats-normal-quantile", 1, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        [[maybe_unused]] auto& heap = rt.heap();
        auto pv = classify_numeric(args[0], heap);
        if (!pv.is_valid())
            return std::unexpected(RuntimeError{VMError{RuntimeErrorCode::TypeError, "%stats-normal-quantile: argument must be a number"}});
        return make_flonum(stats::normal_quantile(pv.as_double()));
    });

    env.register_builtin("%stats-ci", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto xs = one_series(rt, args, 1, "stats:ci");
        if (!xs) return std::unexpected(xs.error());
        auto level = number_param(xs->second[0], heap, "stats:ci", "the confidence level");
        if (!level) return std::unexpected(level.error());
        auto ci = stats::ci_mean(xs->first, *level);
        if (!ci) return std::unexpected(stats::data_error("stats:ci: need at least 2 values and 0 < level < 1"));
        return make_cons(heap, *make_flonum(ci->lower), *make_flonum(ci->upper));
    });

    /// (%stats-t-test-2 x y . options) -> (t-stat p-value df mean-diff); the samples are independent.
    env.register_builtin("%stats-t-test-2", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto in = stats::read_inputs(heap, rt.intern_table(), args, two_slots, 0, "stats:t-test");
        if (!in) return std::unexpected(in.error());
        auto xs = stats::clean(in->one(0), in->missing, "stats:t-test");
        if (!xs) return std::unexpected(xs.error());
        auto ys = stats::clean(in->one(1), in->missing, "stats:t-test");
        if (!ys) return std::unexpected(ys.error());
        auto r = stats::t_test_2(*xs, *ys);
        if (!r) return std::unexpected(stats::data_error("stats:t-test: each sample needs at least 2 values"));
        return flonum_list(heap, {r->t_stat, r->p_value, r->df, r->mean_diff});
    });

    /// (%stats-ols x y . options) -> (slope intercept r2 se-slope se-intercept t-slope t-intercept p-slope p-intercept)
    env.register_builtin("%stats-ols", 2, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto xy = aligned_pair(rt, args, "stats:ols", /*allow_pairwise=*/false);
        if (!xy) return std::unexpected(xy.error());
        auto r = stats::ols((*xy)[0], (*xy)[1]);
        if (!r) return std::unexpected(stats::data_error("stats:ols: need at least 3 rows"));
        return flonum_list(rt.heap(), {r->slope, r->intercept, r->r_squared, r->se_slope, r->se_intercept,
                                       r->t_slope, r->t_intercept, r->p_slope, r->p_intercept});
    });

    /**
     * (%stats-aggregate table keys specs . options)
     *
     * One row per distinct value of the key column(s), in the order they
     * first appear: the keys, then one column per spec. A spec is (count),
     * or (op column) with op count, sum, mean, variance, stddev, sem, min,
     * max or median; its column is named op-column ("mean-pnl"), or count.
     * A statistic a group has too few values for is #f.
     */
    env.register_builtin("%stats-aggregate", 3, true, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto& intern = rt.intern_table();
        const std::string who = "stats:aggregate";
        auto* ft = stats::as_fact_table(heap, args[0]);
        if (!ft) return std::unexpected(stats::data_error(who + ": the first argument must be a fact table"));
        auto missing = stats::read_missing(intern, args.subspan(3), who, false);
        if (!missing) return std::unexpected(missing.error());

        /// Key columns: one column, or a list of them.
        std::vector<std::size_t> keys;
        auto key_specs = stats::list_elements(heap, args[1]);
        if (!key_specs) key_specs = std::vector<LispVal>{args[1]};
        if (key_specs->empty()) return std::unexpected(stats::data_error(who + ": give at least one key column"));
        for (LispVal k : *key_specs) {
            bool by_name = false;
            auto col = stats::column_index(*ft, intern, k, who, by_name);
            if (!col) return std::unexpected(col.error());
            keys.push_back(*col);
        }

        struct Spec { std::string op; std::optional<stats::Series> values; };
        static const std::array<std::string_view, 9> ops_known = {
            "count", "sum", "mean", "variance", "stddev", "sem", "min", "max", "median"};
        std::vector<Spec> specs;
        std::vector<std::string> names;
        for (std::size_t k : keys) names.push_back(ft->col_names[k]);
        auto spec_list = stats::list_elements(heap, args[2]);
        if (!spec_list || spec_list->empty())
            return std::unexpected(stats::data_error(who + ": the specs are a list such as ((mean pnl) (count))"));
        for (LispVal s : *spec_list) {
            auto parts = stats::list_elements(heap, s);
            std::string op;
            if (parts && !parts->empty() && ops::is_boxed((*parts)[0]) && ops::tag((*parts)[0]) == Tag::Symbol)
                if (auto name = intern.get_string(ops::payload((*parts)[0]))) op = *name;
            const bool known = std::find(ops_known.begin(), ops_known.end(), op) != ops_known.end();
            if (!known || parts->size() > 2 || (parts->size() == 1 && op != "count"))
                return std::unexpected(stats::data_error(who + ": a spec is (count) or (op column), op one of "
                    "count, sum, mean, variance, stddev, sem, min, max, median"));
            Spec spec{op, std::nullopt};
            if (parts->size() == 2) {
                auto col = stats::column_series(*ft, intern, (*parts)[1], heap, who);
                if (!col) return std::unexpected(col.error());
                names.push_back(op + "-" + col->name);
                spec.values = std::move(*col);
            } else {
                names.push_back(op);
            }
            specs.push_back(std::move(spec));
        }
        for (std::size_t i = 0; i < names.size(); ++i)
            for (std::size_t j = i + 1; j < names.size(); ++j)
                if (names[i] == names[j])
                    return std::unexpected(stats::data_error(who + ": two result columns would be named " + names[i]));

        /// Groups of live rows (counted in live order, as the series are), in first-seen order.
        std::map<std::vector<LispVal>, std::size_t> group_of;
        std::vector<std::vector<LispVal>> group_keys;
        std::vector<std::vector<std::size_t>> group_rows;
        std::size_t live = 0;
        for (std::size_t r = 0; r < ft->row_count; ++r) {
            if (!ft->live_mask[r]) continue;
            std::vector<LispVal> key;
            for (std::size_t k : keys) key.push_back(ft->columns[k][r]);
            auto [it, inserted] = group_of.emplace(key, group_keys.size());
            if (inserted) {
                group_keys.push_back(std::move(key));
                group_rows.emplace_back();
            }
            group_rows[it->second].push_back(live++);
        }

        auto out = make_fact_table(heap, names);
        if (!out) return std::unexpected(out.error());
        auto* table = heap.try_get_as<ObjectKind::FactTable, types::FactTable>(ops::payload(*out));
        for (std::size_t g = 0; g < group_keys.size(); ++g) {
            std::vector<LispVal> row = group_keys[g];
            for (const auto& spec : specs) {
                if (!spec.values) {
                    row.push_back(*make_fixnum(heap, static_cast<int64_t>(group_rows[g].size())));
                    continue;
                }
                std::vector<double> xs;
                for (std::size_t r : group_rows[g]) {
                    if (spec.values->present[r]) xs.push_back(spec.values->values[r]);
                    else if (*missing == stats::Missing::Error)
                        return std::unexpected(stats::missing_error(who, *spec.values, r));
                }
                if (spec.op == "count") {
                    row.push_back(*make_fixnum(heap, static_cast<int64_t>(xs.size())));
                    continue;
                }
                const auto v = group_statistic(spec.op, xs);
                row.push_back(v ? *make_flonum(*v) : False);
            }
            table->add_row(row);
        }
        return *out;
    });

    /**
     * (%stats-with-columns table columns)
     *
     * A new table: the live rows of `table` with the columns of the alist
     * ((name . values) ...) added, each a list or vector of one value per row.
     */
    env.register_builtin("%stats-with-columns", 2, false, [rt](Args args) -> std::expected<LispVal, RuntimeError> {
        auto& heap = rt.heap();
        auto& intern = rt.intern_table();
        const std::string who = "stats:with-columns";
        auto* ft = stats::as_fact_table(heap, args[0]);
        if (!ft) return std::unexpected(stats::data_error(who + ": the first argument must be a fact table"));
        auto entries = stats::list_elements(heap, args[1]);
        if (!entries) return std::unexpected(stats::data_error(who + ": the columns are an alist ((name . values) ...)"));

        std::vector<std::string> names = ft->col_names;
        std::vector<std::vector<LispVal>> added;
        for (LispVal e : *entries) {
            auto* pair = ops::is_boxed(e) && ops::tag(e) == Tag::HeapObject
                ? heap.try_get_as<ObjectKind::Cons, types::Cons>(ops::payload(e)) : nullptr;
            std::optional<std::string_view> name;
            if (pair && ops::is_boxed(pair->car) && (ops::tag(pair->car) == Tag::Symbol || ops::tag(pair->car) == Tag::String))
                if (auto s = intern.get_string(ops::payload(pair->car))) name = *s;
            if (!name) return std::unexpected(stats::data_error(who + ": each column is (name . values), the name a symbol or string"));
            if (std::find(names.begin(), names.end(), *name) != names.end())
                return std::unexpected(stats::data_error(who + ": the table already has a column " + std::string(*name)));
            std::vector<LispVal> values;
            if (auto* vec = ops::is_boxed(pair->cdr) && ops::tag(pair->cdr) == Tag::HeapObject
                    ? heap.try_get_as<ObjectKind::Vector, types::Vector>(ops::payload(pair->cdr)) : nullptr) {
                values = vec->elements;
            } else if (auto list = stats::list_elements(heap, pair->cdr)) {
                values = std::move(*list);
            } else {
                return std::unexpected(stats::data_error(who + ": the values of " + std::string(*name) + " are a list or vector"));
            }
            if (values.size() != ft->live_count)
                return std::unexpected(stats::data_error(who + ": " + std::string(*name) + " has "
                    + std::to_string(values.size()) + " values; the table has " + std::to_string(ft->live_count) + " rows"));
            names.emplace_back(*name);
            added.push_back(std::move(values));
        }

        auto out = make_fact_table(heap, names);
        if (!out) return std::unexpected(out.error());
        auto* table = heap.try_get_as<ObjectKind::FactTable, types::FactTable>(ops::payload(*out));
        std::size_t live = 0;
        for (std::size_t r = 0; r < ft->row_count; ++r) {
            if (!ft->live_mask[r]) continue;
            std::vector<LispVal> row;
            row.reserve(names.size());
            for (const auto& column : ft->columns) row.push_back(column[r]);
            for (const auto& column : added) row.push_back(column[live]);
            table->add_row(row);
            ++live;
        }
        return *out;
    });
}

} // namespace eta::runtime
