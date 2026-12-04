#include "eta/lightgbm/lightgbm_model.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {

[[nodiscard]] bool approx_equal(const double lhs,
                                const double rhs,
                                const double tol = 1e-9) {
    return std::abs(lhs - rhs) <= tol;
}

[[nodiscard]] bool finite_non_negative(const double value) {
    return std::isfinite(value) && value >= 0.0;
}

int expect_true(const bool condition, const char* message) {
    if (condition) return 0;
    std::cerr << "lightgbm_model_tests: " << message << '\n';
    return 1;
}

/// A deterministic regression problem: y = 2 x0 - x1 + 0.5 x0 x2 + noise.
struct Synthetic {
    std::vector<double> features{};
    std::vector<float> labels{};
    std::int32_t rows{0};
    std::int32_t cols{3};
};

[[nodiscard]] Synthetic make_synthetic(const std::int32_t rows) {
    Synthetic data;
    data.rows = rows;
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    auto uniform = [&state]() {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<double>(state >> 11) / static_cast<double>(1ull << 53);
    };
    for (std::int32_t i = 0; i < rows; ++i) {
        const double x0 = uniform() * 2.0 - 1.0;
        const double x1 = uniform() * 2.0 - 1.0;
        const double x2 = uniform() * 2.0 - 1.0;
        data.features.insert(data.features.end(), {x0, x1, x2});
        data.labels.push_back(static_cast<float>(2.0 * x0 - x1 + 0.5 * x0 * x2 + 0.1 * (uniform() - 0.5)));
    }
    return data;
}

int test_parameters() {
    using namespace eta::lightgbm_sidecar;
    int failures = 0;

    auto defaults = build_booster_parameters({});
    failures += expect_true(defaults.has_value() && *defaults == kDefaultBoosterParameters,
                            "no overrides should give the default parameters");

    auto merged = build_booster_parameters({
        {.key = "learning-rate", .value = "0.05"},
        {.key = "num_leaves", .value = "31"},
        {.key = "objective", .value = "lambdarank"},
    });
    failures += expect_true(merged.has_value(), "valid overrides should build");
    if (merged.has_value()) {
        failures += expect_true(merged->find("learning_rate=0.05") != std::string::npos,
                                "'-' in a name should read as '_'");
        failures += expect_true(merged->find("num_leaves=31") != std::string::npos
                                    && merged->find("num_leaves=8") == std::string::npos,
                                "an override should replace the default");
        failures += expect_true(merged->find("objective=lambdarank") != std::string::npos,
                                "objective should be overridable");
    }

    failures += expect_true(!build_booster_parameters({{.key = "learnin_rate", .value = "0.1"}}).has_value(),
                            "an unknown parameter name should be refused");
    failures += expect_true(!build_booster_parameters({{.key = "Num_Leaves", .value = "4"}}).has_value(),
                            "an upper-case parameter name should be refused");
    failures += expect_true(!build_booster_parameters({{.key = "num_leaves", .value = "4 seed=1"}}).has_value(),
                            "a value with a space should be refused");
    failures += expect_true(!build_booster_parameters({{.key = "num_leaves", .value = ""}}).has_value(),
                            "an empty value should be refused");
    return failures;
}

int test_iterations_batch_and_shap() {
    using namespace eta::lightgbm_sidecar;
    int failures = 0;

    const auto data = make_synthetic(400);
    auto dataset = make_dataset_from_lists(data.features, data.labels, data.rows, data.cols);
    failures += expect_true(dataset.has_value(), "synthetic dataset should build");
    if (!dataset.has_value()) return failures;

    auto params = build_booster_parameters({
        {.key = "learning_rate", .value = "0.1"},
        {.key = "num_leaves", .value = "15"},
        {.key = "min_data_in_leaf", .value = "10"},
        {.key = "feature_fraction", .value = "0.9"},
        {.key = "bagging_fraction", .value = "0.8"},
        {.key = "bagging_freq", .value = "1"},
        {.key = "lambda_l2", .value = "1.0"},
        {.key = "seed", .value = "7"},
    });
    failures += expect_true(params.has_value(), "tuned parameters should build");
    if (!params.has_value()) return failures;
    auto booster = make_booster(*dataset, *params);
    failures += expect_true(booster.has_value(), "booster with tuned parameters should be created");
    if (!booster.has_value()) return failures;

    std::optional<double> l2_at_5;
    std::optional<double> l2_at_1;
    for (int round = 1; round <= 30; ++round) {
        failures += expect_true(train_one_round(*booster, *dataset).has_value(), "training round should succeed");
        if (round == 1) {
            auto l2 = eval_score(*booster, *dataset);
            if (l2.has_value()) l2_at_1 = *l2;
        }
        if (round == 5) {
            auto l2 = eval_score(*booster, *dataset);
            if (l2.has_value()) l2_at_5 = *l2;
        }
    }

    auto iteration = current_iteration(*booster);
    failures += expect_true(iteration.has_value() && *iteration == 30, "current iteration should be 30");

    auto l2_all = eval_score(*booster, *dataset);
    auto l2_first5 = eval_score(*booster, *dataset, EvalOptions{.metric = "l2", .num_iteration = 5});
    failures += expect_true(l2_all.has_value() && l2_first5.has_value() && l2_at_5.has_value() && l2_at_1.has_value(),
                            "evaluations should succeed");
    if (l2_all.has_value() && l2_first5.has_value() && l2_at_5.has_value() && l2_at_1.has_value()) {
        failures += expect_true(approx_equal(*l2_first5, *l2_at_5, 1e-9),
                                "eval with num_iteration 5 should match eval after 5 rounds");
        failures += expect_true(*l2_all < *l2_at_5 && *l2_at_5 < *l2_at_1,
                                "training loss should fall with more iterations");
    }

    auto rmse = eval_score(*booster, *dataset, EvalOptions{.metric = "rmse"});
    failures += expect_true(rmse.has_value() && l2_all.has_value() && approx_equal(*rmse * *rmse, *l2_all, 1e-9),
                            "rmse should be the square root of l2");
    auto l1 = eval_score(*booster, *dataset, EvalOptions{.metric = "l1"});
    failures += expect_true(l1.has_value() && finite_non_negative(*l1), "l1 should be finite and non-negative");
    auto spearman = eval_score(*booster, *dataset, EvalOptions{.metric = "spearman"});
    failures += expect_true(spearman.has_value() && *spearman > 0.9 && *spearman <= 1.0,
                            "spearman on an easy training set should be high");
    failures += expect_true(!eval_score(*booster, *dataset, EvalOptions{.metric = "auc"}).has_value(),
                            "an unknown metric should be refused");
    failures += expect_true(!eval_score(*booster, *dataset, EvalOptions{.metric = "ndcg@3"}).has_value(),
                            "ndcg without groups should be refused");

    const std::vector<double> probe(data.features.begin(), data.features.begin() + 3 * 4);
    auto batch = predict_batch(*booster, probe, 4, 3);
    failures += expect_true(batch.has_value() && batch->rows == 4 && batch->width == 1,
                            "batch prediction should give one value per row");
    auto early = predict_batch(*booster, probe, 4, 3, PredictOptions{.num_iteration = 5});
    failures += expect_true(early.has_value(), "batch prediction with num_iteration should succeed");
    if (batch.has_value()) {
        for (std::int32_t r = 0; r < 4; ++r) {
            const std::vector<double> row(probe.begin() + r * 3, probe.begin() + r * 3 + 3);
            auto single = predict_raw(*booster, row);
            failures += expect_true(single.has_value() && approx_equal(*single, batch->values[static_cast<std::size_t>(r)]),
                                    "batch prediction should match single-row prediction");
            auto single_early = predict_raw(*booster, row, 5);
            if (early.has_value()) {
                failures += expect_true(single_early.has_value()
                                            && approx_equal(*single_early, early->values[static_cast<std::size_t>(r)]),
                                        "num_iteration should apply to single and batch predictions alike");
            }
        }
    }
    failures += expect_true(!predict_batch(*booster, probe, 6, 2).has_value(),
                            "a width that differs from the booster's should be refused");

    auto shap = predict_batch(*booster, probe, 4, 3, PredictOptions{.kind = PredictKind::Contrib});
    failures += expect_true(shap.has_value() && shap->rows == 4 && shap->width == 4,
                            "SHAP should give one value per feature plus the expected value");
    auto raw = predict_batch(*booster, probe, 4, 3, PredictOptions{.kind = PredictKind::Raw});
    if (shap.has_value() && raw.has_value()) {
        for (std::size_t r = 0; r < 4u; ++r) {
            double sum = 0.0;
            for (std::size_t c = 0; c < 4u; ++c) sum += shap->values[r * 4u + c];
            failures += expect_true(approx_equal(sum, raw->values[r], 1e-6),
                                    "SHAP values should sum to the raw score");
        }
        double x0_share = 0.0;
        double x2_share = 0.0;
        for (std::size_t r = 0; r < 4u; ++r) {
            x0_share += std::abs(shap->values[r * 4u]);
            x2_share += std::abs(shap->values[r * 4u + 2u]);
        }
        failures += expect_true(x0_share > x2_share, "x0 should matter more than x2");
    }
    return failures;
}

int test_ranking() {
    using namespace eta::lightgbm_sidecar;
    int failures = 0;

    // 20 dates of 10 assets; relevance 0..4 from the first feature.
    const std::int32_t groups = 20;
    const std::int32_t per_group = 10;
    const auto raw = make_synthetic(groups * per_group);
    std::vector<float> grades;
    grades.reserve(raw.labels.size());
    for (std::size_t i = 0; i < raw.labels.size(); ++i) {
        const double x0 = raw.features[i * 3u];
        grades.push_back(static_cast<float>(std::min(4.0, std::floor((x0 + 1.0) * 2.5))));
    }
    auto dataset = make_dataset_from_lists(raw.features, grades, raw.rows, raw.cols);
    failures += expect_true(dataset.has_value(), "ranking dataset should build");
    if (!dataset.has_value()) return failures;

    failures += expect_true(!set_dataset_group(*dataset, {5, 5}).has_value(),
                            "groups that do not cover the rows should be refused");
    failures += expect_true(!set_dataset_group(*dataset, {0, 200}).has_value(),
                            "an empty group should be refused");
    failures += expect_true(set_dataset_group(*dataset, std::vector<std::int32_t>(groups, per_group)).has_value(),
                            "valid groups should attach");

    auto params = build_booster_parameters({
        {.key = "objective", .value = "lambdarank"},
        {.key = "min_data_in_leaf", .value = "5"},
    });
    failures += expect_true(params.has_value(), "lambdarank parameters should build");
    if (!params.has_value()) return failures;
    auto booster = make_booster(*dataset, *params);
    failures += expect_true(booster.has_value(), "lambdarank booster should be created");
    if (!booster.has_value()) return failures;
    for (int round = 0; round < 20; ++round) {
        failures += expect_true(train_one_round(*booster, *dataset).has_value(), "ranking round should succeed");
    }

    auto ndcg = eval_score(*booster, *dataset, EvalOptions{.metric = "ndcg@3"});
    failures += expect_true(ndcg.has_value() && *ndcg > 0.8 && *ndcg <= 1.0 + 1e-12,
                            "ndcg@3 on the training set should be high and at most 1");
    auto spearman = eval_score(*booster, *dataset, EvalOptions{.metric = "spearman"});
    failures += expect_true(spearman.has_value() && *spearman > 0.5,
                            "per-group spearman should be clearly positive");
    failures += expect_true(!eval_score(*booster, *dataset, EvalOptions{.metric = "ndcg@0"}).has_value(),
                            "ndcg@0 should be refused");
    failures += expect_true(!eval_score(*booster, *dataset, EvalOptions{.metric = "ndcg@x"}).has_value(),
                            "ndcg with a non-numeric cutoff should be refused");
    return failures;
}

} // namespace

int main() {
    using namespace eta::lightgbm_sidecar;

    int failures = 0;

    const std::vector<double> features{
        1.0, 2.0,
        2.0, 1.0,
    };
    const std::vector<float> labels{
        0.0f,
        1.0f,
    };

    auto dataset = make_dataset_from_lists(features, labels, 2, 2);
    failures += expect_true(dataset.has_value(), "dataset creation should succeed");
    if (!dataset.has_value()) {
        return failures == 0 ? 0 : 1;
    }

    auto booster = make_booster(*dataset);
    failures += expect_true(booster.has_value(), "booster creation should succeed");
    if (!booster.has_value()) {
        return failures == 0 ? 0 : 1;
    }

    auto trees_before = num_trees(*booster);
    failures += expect_true(trees_before.has_value(), "num_trees before training should succeed");
    if (trees_before.has_value()) {
        failures += expect_true(*trees_before == 0u, "fresh booster should have zero trees");
    }

    auto train = train_one_round(*booster, *dataset);
    failures += expect_true(train.has_value(), "one training round should succeed");

    auto trees_after = num_trees(*booster);
    failures += expect_true(trees_after.has_value(), "num_trees after training should succeed");
    if (trees_after.has_value()) {
        failures += expect_true(*trees_after >= 1u, "trained booster should have at least one tree");
    }

    auto prediction = predict_raw(*booster, std::vector<double>{1.0, 2.0});
    failures += expect_true(prediction.has_value(), "prediction should succeed");
    if (prediction.has_value()) {
        failures += expect_true(std::isfinite(*prediction), "prediction should be finite");
    }

    auto quality = eval_score(*booster, *dataset);
    failures += expect_true(quality.has_value(), "eval should succeed");
    if (quality.has_value()) {
        failures += expect_true(finite_non_negative(*quality), "eval score should be finite and non-negative");
    }

    auto importance = feature_importance_scalar(*booster);
    failures += expect_true(importance.has_value(), "feature importance should succeed");
    if (importance.has_value()) {
        failures += expect_true(finite_non_negative(*importance), "feature importance should be finite and non-negative");
    }

    auto serialized = serialize_booster(*booster);
    failures += expect_true(serialized.has_value(), "serialize should succeed");

    auto loaded = serialized.has_value()
        ? deserialize_booster(*serialized)
        : std::expected<BoosterModel, std::string>{std::unexpected("serialization failed")};
    failures += expect_true(loaded.has_value(), "load should succeed");
    if (loaded.has_value() && prediction.has_value()) {
        auto reloaded_prediction = predict_raw(*loaded, std::vector<double>{1.0, 2.0});
        failures += expect_true(reloaded_prediction.has_value(), "prediction after reload should succeed");
        if (reloaded_prediction.has_value()) {
            failures += expect_true(
                approx_equal(*prediction, *reloaded_prediction),
                "prediction after reload should match original prediction");
        }
    }

    failures += test_parameters();
    failures += test_iterations_batch_and_shap();
    failures += test_ranking();

    return failures == 0 ? 0 : 1;
}
