#include "eta/lightgbm/lightgbm_model.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <functional>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

#if defined(ETA_LIGHTGBM_STATIC)
#include <LightGBM/utils/log.h>
#endif

namespace eta::lightgbm_sidecar {

namespace {

[[nodiscard]] std::string last_error(std::string_view context) {
    const char* detail = LGBM_GetLastError();
    std::string message(context);
    if (detail != nullptr && detail[0] != '\0') {
        message.append(": ");
        message.append(detail);
    }
    return message;
}

[[nodiscard]] std::expected<void, std::string> check_status(int status, std::string_view context) {
    if (status == 0) return {};
    return std::unexpected(last_error(context));
}

/// The value parameter text gives under any of `aliases` (the last one
/// winning), if any.
[[nodiscard]] std::optional<std::string> parameter_value(
    const std::string_view parameters,
    const std::span<const std::string_view> aliases) {
    std::optional<std::string> found;
    std::size_t pos = 0;
    while (pos < parameters.size()) {
        const auto end = std::min(parameters.find(' ', pos), parameters.size());
        const auto token = parameters.substr(pos, end - pos);
        const auto eq = token.find('=');
        if (eq != std::string_view::npos) {
            const auto key = token.substr(0, eq);
            for (const auto alias : aliases) {
                if (key == alias) found = std::string(token.substr(eq + 1));
            }
        }
        pos = end + 1;
    }
    return found;
}

[[nodiscard]] std::optional<int> parameter_int(
    const std::string_view parameters,
    const std::span<const std::string_view> aliases) {
    auto text = parameter_value(parameters, aliases);
    if (!text) return std::nullopt;
    int value = 0;
    const auto* first = text->data();
    const auto* last = first + text->size();
    auto [ptr, ec] = std::from_chars(first, last, value);
    if (ec != std::errc{} || ptr != last) return std::nullopt;
    return value;
}

constexpr std::array<std::string_view, 5> kThreadAliases = {
    "num_threads", "num_thread", "nthread", "nthreads", "n_jobs"};
constexpr std::array<std::string_view, 2> kVerbosityAliases = {"verbosity", "verbose"};

/// LightGBM's thread count is one setting for the whole process (OpenMP):
/// every C API call that takes parameters sets it, to OpenMP's default when
/// they name none, and a tree learner that finds it changed between rounds
/// warns ("num_threads changed during training") and resizes its buffers.
/// Spawned actors share the process, so every call the sidecar makes
/// passes the same count: the last one a booster was created with (0,
/// OpenMP's default, until then).
std::atomic<int> g_num_threads{0};

[[nodiscard]] std::string thread_parameter() {
    return "num_threads=" + std::to_string(g_num_threads.load());
}

/// LightGBM keeps its log level per OS thread, set when parameters name a
/// verbosity; an actor may run on any of the scheduler's threads, so the
/// booster's level is set again before each call that can log.
void apply_log_level(const int verbosity) {
#if defined(ETA_LIGHTGBM_STATIC)
    using LightGBM::Log;
    using LightGBM::LogLevel;
    Log::ResetLogLevel(
        verbosity < 0 ? LogLevel::Fatal
        : verbosity == 0 ? LogLevel::Warning
        : verbosity == 1 ? LogLevel::Info
                         : LogLevel::Debug);
#else
    (void)verbosity;
#endif
}

/// Datasets are built so that booster parameters (min_data_in_leaf in
/// particular) can differ from one booster to the next on the same data.
constexpr const char* kDatasetParameters = "feature_pre_filter=false verbosity=-1";

[[nodiscard]] int predict_type_code(const PredictKind kind) {
    switch (kind) {
        case PredictKind::Raw: return C_API_PREDICT_RAW_SCORE;
        case PredictKind::Contrib: return C_API_PREDICT_CONTRIB;
        case PredictKind::Normal: break;
    }
    return C_API_PREDICT_NORMAL;
}

[[nodiscard]] std::expected<std::vector<double>, std::string> predict_for_matrix(
    const BoosterHandle booster,
    const std::string& parameters,
    const std::vector<double>& matrix,
    const std::int32_t row_count,
    const std::int32_t feature_count,
    const PredictKind kind = PredictKind::Normal,
    const int num_iteration = 0) {
    const int predict_type = predict_type_code(kind);
    const int iterations = num_iteration > 0 ? num_iteration : -1;
    int64_t out_len = 0;
    auto calc = check_status(
        LGBM_BoosterCalcNumPredict(
            booster,
            row_count,
            predict_type,
            0,
            iterations,
            &out_len),
        "lgbm: failed to compute prediction output size");
    if (!calc) return std::unexpected(calc.error());

    if (out_len <= 0) {
        return std::unexpected(std::string("lgbm: prediction output size must be positive"));
    }

    std::vector<double> output(static_cast<std::size_t>(out_len), 0.0);
    int64_t written = 0;
    auto pred = check_status(
        LGBM_BoosterPredictForMat(
            booster,
            matrix.data(),
            C_API_DTYPE_FLOAT64,
            row_count,
            feature_count,
            1,
            predict_type,
            0,
            iterations,
            parameters.c_str(),
            &written,
            output.data()),
        "lgbm: prediction failed");
    if (!pred) return std::unexpected(pred.error());

    if (written <= 0) {
        return std::unexpected(std::string("lgbm: prediction wrote no outputs"));
    }

    output.resize(static_cast<std::size_t>(written));
    return output;
}

[[nodiscard]] std::expected<void, std::string> check_feature_width(
    const BoosterHandle booster,
    const std::int32_t width) {
    int feature_count = 0;
    auto get_num_feature = check_status(
        LGBM_BoosterGetNumFeature(booster, &feature_count),
        "lgbm: failed to read booster feature count");
    if (!get_num_feature) return std::unexpected(get_num_feature.error());

    if (feature_count <= 0) {
        return std::unexpected(std::string("lgbm: booster has no features"));
    }
    if (width != feature_count) {
        return std::unexpected(
            "lgbm: feature row width (" + std::to_string(width)
            + ") does not match booster feature count (" + std::to_string(feature_count) + ")");
    }
    return {};
}

[[nodiscard]] bool valid_parameter_key(const std::string& key) {
    if (key.empty()) return false;
    return std::all_of(key.begin(), key.end(), [](const char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

[[nodiscard]] bool valid_parameter_value(const std::string& value) {
    if (value.empty()) return false;
    return std::none_of(value.begin(), value.end(), [](const char c) {
        return c == '=' || c == ' ' || c == '\t' || c == '\n' || c == '\r'
            || c == '\v' || c == '\f';
    });
}

/// Every parameter name and alias LightGBM knows, from its own table; empty
/// when the table cannot be read (names are then not checked).
[[nodiscard]] const std::set<std::string>& known_parameter_names() {
    static const std::set<std::string> names = [] {
        std::set<std::string> out;
        int64_t needed = 0;
        std::vector<char> buffer(1u << 16, '\0');
        if (LGBM_DumpParamAliases(static_cast<int64_t>(buffer.size()), &needed, buffer.data()) != 0) {
            return out;
        }
        if (needed > static_cast<int64_t>(buffer.size())) {
            buffer.assign(static_cast<std::size_t>(needed), '\0');
            if (LGBM_DumpParamAliases(needed, &needed, buffer.data()) != 0) return out;
        }
        // The table is JSON whose strings are all names: {"param": ["alias", ...], ...}.
        const std::string_view json(buffer.data());
        std::size_t pos = 0;
        while ((pos = json.find('"', pos)) != std::string_view::npos) {
            const auto end = json.find('"', pos + 1);
            if (end == std::string_view::npos) break;
            out.emplace(json.substr(pos + 1, end - pos - 1));
            pos = end + 1;
        }
        return out;
    }();
    return names;
}

/// Row ranges [begin, end) that metrics are computed over: one per group,
/// or the whole dataset when no groups are set.
[[nodiscard]] std::vector<std::pair<std::size_t, std::size_t>> metric_segments(
    const DatasetStorage& data) {
    std::vector<std::pair<std::size_t, std::size_t>> segments;
    const auto rows = static_cast<std::size_t>(data.row_count);
    if (data.group_sizes.empty()) {
        segments.emplace_back(0u, rows);
        return segments;
    }
    std::size_t begin = 0;
    for (const auto size : data.group_sizes) {
        const std::size_t end = begin + static_cast<std::size_t>(size);
        segments.emplace_back(begin, end);
        begin = end;
    }
    return segments;
}

/// Average ranks (1-based), ties sharing the mean of their positions.
[[nodiscard]] std::vector<double> average_ranks(const std::vector<double>& values) {
    std::vector<std::size_t> order(values.size());
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](const std::size_t a, const std::size_t b) {
        return values[a] < values[b];
    });
    std::vector<double> ranks(values.size(), 0.0);
    std::size_t i = 0;
    while (i < order.size()) {
        std::size_t j = i + 1;
        while (j < order.size() && values[order[j]] == values[order[i]]) ++j;
        const double rank = (static_cast<double>(i) + static_cast<double>(j - 1)) / 2.0 + 1.0;
        for (std::size_t k = i; k < j; ++k) ranks[order[k]] = rank;
        i = j;
    }
    return ranks;
}

/// Pearson correlation of two equal-length series; nullopt when either is
/// constant.
[[nodiscard]] std::optional<double> pearson(const std::vector<double>& x, const std::vector<double>& y) {
    const auto n = static_cast<double>(x.size());
    const double mx = std::accumulate(x.begin(), x.end(), 0.0) / n;
    const double my = std::accumulate(y.begin(), y.end(), 0.0) / n;
    double sxy = 0.0;
    double sxx = 0.0;
    double syy = 0.0;
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double dx = x[i] - mx;
        const double dy = y[i] - my;
        sxy += dx * dy;
        sxx += dx * dx;
        syy += dy * dy;
    }
    if (sxx <= 0.0 || syy <= 0.0) return std::nullopt;
    return sxy / std::sqrt(sxx * syy);
}

[[nodiscard]] std::expected<double, std::string> spearman_metric(
    const DatasetStorage& data,
    const std::vector<double>& scores) {
    double total = 0.0;
    std::size_t counted = 0;
    for (const auto& [begin, end] : metric_segments(data)) {
        if (end - begin < 2u) continue;
        std::vector<double> predicted(scores.begin() + static_cast<std::ptrdiff_t>(begin),
                                      scores.begin() + static_cast<std::ptrdiff_t>(end));
        std::vector<double> actual;
        actual.reserve(end - begin);
        for (std::size_t i = begin; i < end; ++i) {
            actual.push_back(static_cast<double>(data.labels[i]));
        }
        auto rho = pearson(average_ranks(predicted), average_ranks(actual));
        if (!rho) continue;
        total += *rho;
        ++counted;
    }
    if (counted == 0u) {
        return std::unexpected(std::string(
            "lgbm: spearman is undefined: no group has two or more rows with varying "
            "labels and predictions"));
    }
    return total / static_cast<double>(counted);
}

/// NDCG@k as LightGBM computes it: gain 2^label - 1, discount
/// 1 / log2(position + 1), and a query whose ideal DCG is zero scores 1.
[[nodiscard]] std::expected<double, std::string> ndcg_metric(
    const DatasetStorage& data,
    const std::vector<double>& scores,
    const std::size_t k) {
    if (data.group_sizes.empty()) {
        return std::unexpected(std::string(
            "lgbm: ndcg needs query groups; set them with dataset-set-group!"));
    }
    auto gain = [](const double label) { return std::exp2(label) - 1.0; };
    double total = 0.0;
    std::size_t counted = 0;
    for (const auto& [begin, end] : metric_segments(data)) {
        const std::size_t n = end - begin;
        std::vector<std::size_t> by_score(n);
        std::iota(by_score.begin(), by_score.end(), begin);
        std::stable_sort(by_score.begin(), by_score.end(), [&](const std::size_t a, const std::size_t b) {
            return scores[a] > scores[b];
        });
        std::vector<double> ideal;
        ideal.reserve(n);
        for (std::size_t i = begin; i < end; ++i) {
            ideal.push_back(static_cast<double>(data.labels[i]));
        }
        std::sort(ideal.begin(), ideal.end(), std::greater<>());

        const std::size_t cutoff = std::min(k, n);
        double dcg = 0.0;
        double idcg = 0.0;
        for (std::size_t pos = 0; pos < cutoff; ++pos) {
            const double discount = 1.0 / std::log2(static_cast<double>(pos) + 2.0);
            dcg += gain(static_cast<double>(data.labels[by_score[pos]])) * discount;
            idcg += gain(ideal[pos]) * discount;
        }
        total += idcg > 0.0 ? dcg / idcg : 1.0;
        ++counted;
    }
    return total / static_cast<double>(counted);
}

[[nodiscard]] std::expected<std::size_t, std::string> parse_ndcg_cutoff(const std::string& metric) {
    const std::string digits = metric.substr(5);
    std::size_t k = 0;
    const auto* first = digits.data();
    const auto* last = digits.data() + digits.size();
    const auto [ptr, ec] = std::from_chars(first, last, k);
    if (digits.empty() || ec != std::errc{} || ptr != last || k == 0u) {
        return std::unexpected(
            "lgbm: metric '" + metric + "' needs a positive cutoff, as in ndcg@5");
    }
    return k;
}

} // namespace

DatasetStorage::~DatasetStorage() {
    if (handle != nullptr) {
        (void)LGBM_DatasetFree(handle);
        handle = nullptr;
    }
}

BoosterStorage::~BoosterStorage() {
    if (handle != nullptr) {
        (void)LGBM_BoosterFree(handle);
        handle = nullptr;
    }
}

std::expected<DatasetModel, std::string> make_dataset_from_lists(
    std::vector<double> features,
    std::vector<float> labels,
    const std::int32_t row_count,
    const std::int32_t feature_count) {
    if (row_count <= 0 || feature_count <= 0) {
        return std::unexpected(std::string("lgbm: dataset requires positive row and feature counts"));
    }

    const std::size_t expected_feature_values =
        static_cast<std::size_t>(row_count) * static_cast<std::size_t>(feature_count);
    if (features.size() != expected_feature_values) {
        return std::unexpected(std::string("lgbm: feature buffer size does not match row/feature counts"));
    }
    if (labels.size() != static_cast<std::size_t>(row_count)) {
        return std::unexpected(std::string("lgbm: label count does not match row count"));
    }

    auto storage = std::make_shared<DatasetStorage>();
    storage->features = std::move(features);
    storage->labels = std::move(labels);
    storage->row_count = row_count;
    storage->feature_count = feature_count;

    auto create = check_status(
        LGBM_DatasetCreateFromMat(
            storage->features.data(),
            C_API_DTYPE_FLOAT64,
            storage->row_count,
            storage->feature_count,
            1,
            (std::string(kDatasetParameters) + " " + thread_parameter()).c_str(),
            nullptr,
            &storage->handle),
        "lgbm: failed to create dataset from matrix");
    if (!create) return std::unexpected(create.error());

    auto set_label = check_status(
        LGBM_DatasetSetField(
            storage->handle,
            "label",
            storage->labels.data(),
            storage->row_count,
            C_API_DTYPE_FLOAT32),
        "lgbm: failed to attach labels to dataset");
    if (!set_label) return std::unexpected(set_label.error());

    return DatasetModel{.storage = std::move(storage)};
}

std::expected<void, std::string> set_dataset_group(
    DatasetModel& dataset,
    std::vector<std::int32_t> group_sizes) {
    if (!dataset.storage || dataset.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: dataset handle is invalid"));
    }
    if (group_sizes.empty()) {
        return std::unexpected(std::string("lgbm: group sizes must not be empty"));
    }
    std::int64_t total = 0;
    for (const auto size : group_sizes) {
        if (size <= 0) {
            return std::unexpected(std::string("lgbm: group sizes must be positive"));
        }
        total += size;
    }
    if (total != dataset.storage->row_count) {
        return std::unexpected(
            "lgbm: group sizes sum to " + std::to_string(total)
            + " but the dataset has " + std::to_string(dataset.storage->row_count) + " rows");
    }

    auto set_group = check_status(
        LGBM_DatasetSetField(
            dataset.storage->handle,
            "group",
            group_sizes.data(),
            static_cast<int>(group_sizes.size()),
            C_API_DTYPE_INT32),
        "lgbm: failed to attach groups to dataset");
    if (!set_group) return std::unexpected(set_group.error());

    dataset.storage->group_sizes = std::move(group_sizes);
    return {};
}

std::expected<std::string, std::string> build_booster_parameters(
    const std::vector<BoosterParameter>& overrides) {
    std::vector<BoosterParameter> merged;
    std::string_view defaults = kDefaultBoosterParameters;
    while (!defaults.empty()) {
        const auto space = defaults.find(' ');
        const auto token = defaults.substr(0, space);
        const auto eq = token.find('=');
        merged.push_back(BoosterParameter{
            .key = std::string(token.substr(0, eq)),
            .value = std::string(token.substr(eq + 1)),
        });
        if (space == std::string_view::npos) break;
        defaults.remove_prefix(space + 1);
    }

    for (const auto& override_param : overrides) {
        std::string key = override_param.key;
        std::replace(key.begin(), key.end(), '-', '_');
        if (!valid_parameter_key(key)) {
            return std::unexpected(
                "lgbm: parameter name '" + override_param.key
                + "' must be lower-case letters, digits, '-' or '_'");
        }
        const auto& known = known_parameter_names();
        if (!known.empty() && !known.contains(key)) {
            return std::unexpected("lgbm: unknown LightGBM parameter '" + key + "'");
        }
        if (!valid_parameter_value(override_param.value)) {
            return std::unexpected(
                "lgbm: parameter '" + key
                + "' needs a non-empty value without spaces or '='");
        }
        auto existing = std::find_if(merged.begin(), merged.end(), [&](const BoosterParameter& p) {
            return p.key == key;
        });
        if (existing != merged.end()) {
            existing->value = override_param.value;
        } else {
            merged.push_back(BoosterParameter{.key = std::move(key), .value = override_param.value});
        }
    }

    std::string text;
    for (const auto& p : merged) {
        if (!text.empty()) text.push_back(' ');
        text.append(p.key);
        text.push_back('=');
        text.append(p.value);
    }
    return text;
}

std::expected<BoosterModel, std::string> make_booster(
    const DatasetModel& dataset,
    const std::string_view parameters) {
    if (!dataset.storage || dataset.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: dataset handle is invalid"));
    }

    std::string text(parameters);
    if (parameter_value(text, kThreadAliases)) {
        if (auto threads = parameter_int(text, kThreadAliases)) g_num_threads.store(*threads);
    } else {
        text += " " + thread_parameter();
    }

    auto storage = std::make_shared<BoosterStorage>();
    storage->verbosity = parameter_int(text, kVerbosityAliases).value_or(1);
    apply_log_level(storage->verbosity);
    auto create = check_status(
        LGBM_BoosterCreate(dataset.storage->handle, text.c_str(), &storage->handle),
        "lgbm: failed to create booster");
    if (!create) return std::unexpected(create.error());

    storage->training_data = dataset.storage;
    return BoosterModel{.storage = std::move(storage)};
}

std::expected<void, std::string> train_one_round(
    BoosterModel& booster,
    const DatasetModel& dataset) {
    if (!booster.storage || booster.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: booster handle is invalid"));
    }
    if (!dataset.storage || dataset.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: dataset handle is invalid"));
    }

    apply_log_level(booster.storage->verbosity);
    if (!booster.storage->training_data
        || booster.storage->training_data->handle != dataset.storage->handle) {
        auto reset = check_status(
            LGBM_BoosterResetTrainingData(booster.storage->handle, dataset.storage->handle),
            "lgbm: failed to reset booster training dataset");
        if (!reset) return std::unexpected(reset.error());
        booster.storage->training_data = dataset.storage;
    }

    int is_finished = 0;
    auto update = check_status(
        LGBM_BoosterUpdateOneIter(booster.storage->handle, &is_finished),
        "lgbm: failed to run one training iteration");
    if (!update) return std::unexpected(update.error());
    return {};
}

std::expected<PredictBatch, std::string> predict_batch(
    const BoosterModel& booster,
    const std::vector<double>& matrix,
    const std::int32_t row_count,
    const std::int32_t feature_count,
    const PredictOptions& options) {
    if (!booster.storage || booster.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: booster handle is invalid"));
    }
    if (row_count <= 0 || feature_count <= 0) {
        return std::unexpected(std::string("lgbm: prediction needs at least one row and one feature"));
    }
    if (matrix.size() != static_cast<std::size_t>(row_count) * static_cast<std::size_t>(feature_count)) {
        return std::unexpected(std::string("lgbm: feature buffer size does not match row/feature counts"));
    }
    auto width_ok = check_feature_width(booster.storage->handle, feature_count);
    if (!width_ok) return std::unexpected(width_ok.error());

    apply_log_level(booster.storage->verbosity);
    auto outputs = predict_for_matrix(
        booster.storage->handle,
        thread_parameter(),
        matrix,
        row_count,
        feature_count,
        options.kind,
        options.num_iteration);
    if (!outputs) return std::unexpected(outputs.error());

    const auto rows = static_cast<std::size_t>(row_count);
    if (outputs->size() % rows != 0u) {
        return std::unexpected(
            "lgbm: prediction output size (" + std::to_string(outputs->size())
            + ") is not a multiple of the row count (" + std::to_string(rows) + ")");
    }
    const auto width = static_cast<std::int32_t>(outputs->size() / rows);
    return PredictBatch{.values = std::move(*outputs), .rows = row_count, .width = width};
}

std::expected<double, std::string> predict_raw(
    const BoosterModel& booster,
    const std::vector<double>& feature_row,
    const int num_iteration) {
    if (!booster.storage || booster.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: booster handle is invalid"));
    }
    if (feature_row.empty()) {
        return std::unexpected(std::string("lgbm: feature row must not be empty"));
    }

    auto batch = predict_batch(
        booster,
        feature_row,
        1,
        static_cast<std::int32_t>(feature_row.size()),
        PredictOptions{.kind = PredictKind::Normal, .num_iteration = num_iteration});
    if (!batch) return std::unexpected(batch.error());
    return batch->values.front();
}

std::expected<double, std::string> eval_score(
    const BoosterModel& booster,
    const DatasetModel& dataset,
    const EvalOptions& options) {
    if (!booster.storage || booster.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: booster handle is invalid"));
    }
    if (!dataset.storage || dataset.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: dataset handle is invalid"));
    }
    if (dataset.storage->row_count <= 0) {
        return std::unexpected(std::string("lgbm: dataset is empty"));
    }

    const std::string& metric = options.metric;
    const bool is_ndcg = metric.rfind("ndcg@", 0) == 0;
    if (!(metric == "l2" || metric == "rmse" || metric == "l1" || metric == "spearman" || is_ndcg)) {
        return std::unexpected(
            "lgbm: unknown metric '" + metric
            + "' (expected l2, rmse, l1, spearman or ndcg@k)");
    }
    std::size_t ndcg_k = 0;
    if (is_ndcg) {
        auto k = parse_ndcg_cutoff(metric);
        if (!k) return std::unexpected(k.error());
        ndcg_k = *k;
    }

    apply_log_level(booster.storage->verbosity);
    auto outputs = predict_for_matrix(
        booster.storage->handle,
        thread_parameter(),
        dataset.storage->features,
        dataset.storage->row_count,
        dataset.storage->feature_count,
        PredictKind::Normal,
        options.num_iteration);
    if (!outputs) return std::unexpected(outputs.error());

    const std::size_t rows = static_cast<std::size_t>(dataset.storage->row_count);
    if (outputs->size() < rows) {
        return std::unexpected(
            "lgbm: prediction output size (" + std::to_string(outputs->size())
            + ") is smaller than row count (" + std::to_string(rows) + ")");
    }

    const std::size_t stride = outputs->size() / rows;
    if (stride == 0u) {
        return std::unexpected(std::string("lgbm: invalid prediction stride"));
    }

    std::vector<double> scores(rows, 0.0);
    for (std::size_t i = 0; i < rows; ++i) scores[i] = (*outputs)[i * stride];

    if (metric == "spearman") return spearman_metric(*dataset.storage, scores);
    if (is_ndcg) return ndcg_metric(*dataset.storage, scores, ndcg_k);

    double error_sum = 0.0;
    for (std::size_t i = 0; i < rows; ++i) {
        const double error = scores[i] - static_cast<double>(dataset.storage->labels[i]);
        error_sum += metric == "l1" ? std::abs(error) : error * error;
    }
    const double mean = error_sum / static_cast<double>(rows);
    return metric == "rmse" ? std::sqrt(mean) : mean;
}

std::expected<std::int64_t, std::string> current_iteration(const BoosterModel& booster) {
    if (!booster.storage || booster.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: booster handle is invalid"));
    }
    int out_iteration = 0;
    auto status = check_status(
        LGBM_BoosterGetCurrentIteration(booster.storage->handle, &out_iteration),
        "lgbm: failed to read current iteration");
    if (!status) return std::unexpected(status.error());
    return static_cast<std::int64_t>(out_iteration);
}

std::expected<std::uint64_t, std::string> num_trees(const BoosterModel& booster) {
    if (!booster.storage || booster.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: booster handle is invalid"));
    }

    int out_trees = 0;
    auto status = check_status(
        LGBM_BoosterNumberOfTotalModel(booster.storage->handle, &out_trees),
        "lgbm: failed to read number of trees");
    if (!status) return std::unexpected(status.error());

    if (out_trees < 0) {
        return std::unexpected(std::string("lgbm: reported negative number of trees"));
    }
    return static_cast<std::uint64_t>(out_trees);
}

std::expected<double, std::string> feature_importance_scalar(const BoosterModel& booster) {
    if (!booster.storage || booster.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: booster handle is invalid"));
    }

    int feature_count = 0;
    auto get_count = check_status(
        LGBM_BoosterGetNumFeature(booster.storage->handle, &feature_count),
        "lgbm: failed to read feature count for importance");
    if (!get_count) return std::unexpected(get_count.error());
    if (feature_count <= 0) return 0.0;

    std::vector<double> importances(static_cast<std::size_t>(feature_count), 0.0);
    auto imp = check_status(
        LGBM_BoosterFeatureImportance(
            booster.storage->handle,
            -1,
            C_API_FEATURE_IMPORTANCE_GAIN,
            importances.data()),
        "lgbm: failed to compute feature importance");
    if (!imp) return std::unexpected(imp.error());

    return std::accumulate(importances.begin(), importances.end(), 0.0);
}

std::expected<std::string, std::string> serialize_booster(const BoosterModel& booster) {
    if (!booster.storage || booster.storage->handle == nullptr) {
        return std::unexpected(std::string("lgbm: booster handle is invalid"));
    }

    int64_t output_len = 0;
    int64_t buffer_len = 4096;
    std::vector<char> buffer(static_cast<std::size_t>(buffer_len), '\0');
    auto first_pass = check_status(
        LGBM_BoosterSaveModelToString(
            booster.storage->handle,
            0,
            -1,
            C_API_FEATURE_IMPORTANCE_GAIN,
            buffer_len,
            &output_len,
            buffer.data()),
        "lgbm: failed to serialize model");
    if (!first_pass) return std::unexpected(first_pass.error());

    if (output_len <= 0) {
        return std::unexpected(std::string("lgbm: serialized model length must be positive"));
    }

    if (output_len > buffer_len) {
        buffer_len = output_len;
        buffer.assign(static_cast<std::size_t>(buffer_len), '\0');
        auto second_pass = check_status(
            LGBM_BoosterSaveModelToString(
                booster.storage->handle,
                0,
                -1,
                C_API_FEATURE_IMPORTANCE_GAIN,
                buffer_len,
                &output_len,
                buffer.data()),
            "lgbm: failed to serialize model");
        if (!second_pass) return std::unexpected(second_pass.error());
    }

    return std::string(buffer.data());
}

std::expected<BoosterModel, std::string> deserialize_booster(const std::string_view model_text) {
    if (model_text.empty()) {
        return std::unexpected(std::string("lgbm: model text must not be empty"));
    }

    auto storage = std::make_shared<BoosterStorage>();
    int out_iterations = 0;
    auto load = check_status(
        LGBM_BoosterLoadModelFromString(
            std::string(model_text).c_str(),
            &out_iterations,
            &storage->handle),
        "lgbm: failed to deserialize model");
    if (!load) return std::unexpected(load.error());

    return BoosterModel{.storage = std::move(storage)};
}

} // namespace eta::lightgbm_sidecar
