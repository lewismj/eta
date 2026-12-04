#pragma once

/**
 * @file lightgbm_model.h
 * @brief LightGBM-backed model bridge used by sidecar primitives.
 */

#include <LightGBM/c_api.h>

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace eta::lightgbm_sidecar {

/**
 * @brief Backing storage for one LightGBM dataset.
 */
struct DatasetStorage {
    DatasetHandle handle{nullptr};
    std::int32_t row_count{0};
    std::int32_t feature_count{0};
    std::vector<double> features{};
    std::vector<float> labels{};
    /// Query (group) sizes in row order, for ranking; empty when unset.
    std::vector<std::int32_t> group_sizes{};

    DatasetStorage() = default;
    DatasetStorage(const DatasetStorage&) = delete;
    DatasetStorage& operator=(const DatasetStorage&) = delete;
    DatasetStorage(DatasetStorage&&) = delete;
    DatasetStorage& operator=(DatasetStorage&&) = delete;
    ~DatasetStorage();
};

/**
 * @brief User-visible dataset wrapper held by Eta native objects.
 */
struct DatasetModel {
    std::shared_ptr<DatasetStorage> storage{};
};

/**
 * @brief Backing storage for one LightGBM booster.
 */
struct BoosterStorage {
    BoosterHandle handle{nullptr};
    std::shared_ptr<DatasetStorage> training_data{};
    /// Parameters for prediction: the booster's own thread count, if it
    /// set one. LightGBM applies a predict call's num_threads to OpenMP
    /// globally, so predicting with the default would undo a booster's
    /// num_threads=1 for the training rounds that follow.
    std::string predict_parameters{};

    BoosterStorage() = default;
    BoosterStorage(const BoosterStorage&) = delete;
    BoosterStorage& operator=(const BoosterStorage&) = delete;
    BoosterStorage(BoosterStorage&&) = delete;
    BoosterStorage& operator=(BoosterStorage&&) = delete;
    ~BoosterStorage();
};

/**
 * @brief User-visible booster wrapper held by Eta native objects.
 */
struct BoosterModel {
    std::shared_ptr<BoosterStorage> storage{};
};

/**
 * @brief Construct one dataset from dense row-major matrix + labels.
 */
[[nodiscard]] std::expected<DatasetModel, std::string> make_dataset_from_lists(
    std::vector<double> features,
    std::vector<float> labels,
    std::int32_t row_count,
    std::int32_t feature_count);

/**
 * @brief Attach query (group) sizes to a dataset, for ranking objectives.
 *
 * Sizes are consecutive runs of rows; they must be positive and sum to the
 * row count. Set them before creating a booster on the dataset.
 */
[[nodiscard]] std::expected<void, std::string> set_dataset_group(
    DatasetModel& dataset,
    std::vector<std::int32_t> group_sizes);

/**
 * @brief One booster parameter, already in LightGBM spelling.
 */
struct BoosterParameter {
    std::string key{};
    std::string value{};
};

/**
 * @brief The parameters every booster starts from; overrides replace them.
 */
inline constexpr std::string_view kDefaultBoosterParameters =
    "objective=regression metric=l2 min_data_in_leaf=1 num_leaves=8 verbosity=-1";

/**
 * @brief Merge overrides into the default parameters as LightGBM text.
 *
 * Keys may use '-' for '_' (`learning-rate`); they must be lower-case
 * letters, digits and '_'. Values must be non-empty and hold no whitespace
 * or '='. A later override of the same key wins.
 */
[[nodiscard]] std::expected<std::string, std::string> build_booster_parameters(
    const std::vector<BoosterParameter>& overrides);

/**
 * @brief Construct one booster from a dataset using default parameters.
 */
[[nodiscard]] std::expected<BoosterModel, std::string> make_booster(
    const DatasetModel& dataset,
    std::string_view parameters = kDefaultBoosterParameters);

/**
 * @brief Run one real LightGBM training update.
 */
[[nodiscard]] std::expected<void, std::string> train_one_round(
    BoosterModel& booster,
    const DatasetModel& dataset);

/**
 * @brief What a prediction returns per row.
 */
enum class PredictKind {
    Normal,   ///< transformed score (e.g. probability for binary)
    Raw,      ///< untransformed score
    Contrib,  ///< SHAP values: one per feature, then the expected value
};

/**
 * @brief Prediction options; num_iteration <= 0 uses every iteration.
 */
struct PredictOptions {
    PredictKind kind{PredictKind::Normal};
    int num_iteration{0};
};

/**
 * @brief Row-major prediction output: `rows` x `width` values.
 */
struct PredictBatch {
    std::vector<double> values{};
    std::int32_t rows{0};
    std::int32_t width{0};
};

/**
 * @brief Predict many rows at once from a dense row-major matrix.
 *
 * `width` is 1 for a single-output model and `feature_count + 1` for
 * contributions (the last column is the expected value).
 */
[[nodiscard]] std::expected<PredictBatch, std::string> predict_batch(
    const BoosterModel& booster,
    const std::vector<double>& matrix,
    std::int32_t row_count,
    std::int32_t feature_count,
    const PredictOptions& options = {});

/**
 * @brief Predict one scalar score from one feature row.
 */
[[nodiscard]] std::expected<double, std::string> predict_raw(
    const BoosterModel& booster,
    const std::vector<double>& feature_row,
    int num_iteration = 0);

/**
 * @brief Evaluation options.
 *
 * Metrics: `l2` (mean squared error, the default), `rmse`, `l1`,
 * `ndcg@k` (needs groups; LightGBM's gain 2^label - 1) and `spearman`
 * (rank correlation, averaged over groups when the dataset has them).
 * num_iteration <= 0 uses every iteration.
 */
struct EvalOptions {
    std::string metric{"l2"};
    int num_iteration{0};
};

/**
 * @brief Evaluate a booster on a dataset with one metric.
 */
[[nodiscard]] std::expected<double, std::string> eval_score(
    const BoosterModel& booster,
    const DatasetModel& dataset,
    const EvalOptions& options = {});

/**
 * @brief Number of boosting iterations completed so far.
 */
[[nodiscard]] std::expected<std::int64_t, std::string> current_iteration(
    const BoosterModel& booster);

/**
 * @brief Return total number of trees in the booster.
 */
[[nodiscard]] std::expected<std::uint64_t, std::string> num_trees(
    const BoosterModel& booster);

/**
 * @brief Return scalar summary of gain-based feature importance.
 */
[[nodiscard]] std::expected<double, std::string> feature_importance_scalar(
    const BoosterModel& booster);

/**
 * @brief Serialize booster to LightGBM model text.
 */
[[nodiscard]] std::expected<std::string, std::string> serialize_booster(
    const BoosterModel& booster);

/**
 * @brief Load booster from LightGBM model text.
 */
[[nodiscard]] std::expected<BoosterModel, std::string> deserialize_booster(std::string_view model_text);

} // namespace eta::lightgbm_sidecar
