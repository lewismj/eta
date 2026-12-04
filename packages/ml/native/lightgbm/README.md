# Eta LightGBM 

This package is an independent native sidecar package under
`packages/ml/native/lightgbm`.

It provides:

- a package manifest with native sidecar metadata (`eta.toml`)
- a package-local native build (`CMakeLists.txt`)
- a sidecar entrypoint (`eta_register_lgbm_extension_v1`)
- LightGBM C API hooks behind registered `lgbm/*` primitives
- package-local C++ unit tests and Eta smoke tests

Host sidecar artifacts are staged under `libs/<arch>/`:

- `libs/amd64/eta_lightgbm.dll` (Windows x86_64)
- `libs/amd64/libeta_lightgbm.so` (Linux x86_64)
- `libs/amd64/libeta_lightgbm.dylib` (macOS x86_64)
- `libs/arm64/libeta_lightgbm.dylib` (macOS arm64)

The CMake fetch helper is pinned to LightGBM tag `v4.6.0`:
`cmake/FetchLightGBM.cmake`.

## Eta API

The package exports the `ml.lightgbm` module with these bindings:

| Binding | What it does |
|---|---|
| `dataset-from-list features labels` | A dataset from rows (a list or vector of lists or vectors of numbers) and one label per row |
| `dataset-from-facttable fact-table feature-cols label-col` | A dataset from fact-table columns |
| `dataset-set-group! dataset sizes` | Query groups for ranking: consecutive runs of rows, summing to the row count; set them before `booster-create` |
| `booster-create dataset . params` | A booster, with LightGBM parameters as `'name value` pairs |
| `train! booster dataset` | One boosting iteration |
| `predict booster feature-row . options` | The score for one row |
| `predict-batch booster rows . options` | A vector of scores, one per row |
| `shap-values booster rows . options` | SHAP values per row: one per feature, then the expected value |
| `eval booster dataset . options` | One metric on a dataset |
| `current-iteration booster` | Iterations completed |
| `num-trees booster` | Trees in the model |
| `feature-importance booster` | Total gain importance (a scalar) |
| `save booster path` / `load path` | LightGBM model text on disk |

### Parameters

`booster-create` takes any LightGBM parameter or alias; `-` in a name reads
as `_`, so `'learning-rate` is `learning_rate`. Values may be numbers,
`#t`/`#f`, symbols, strings, or lists (joined with commas, for `'label-gain`).
A name LightGBM does not know is an error, so a typo is not silently ignored.

Defaults, which any parameter overrides: `objective=regression metric=l2
min_data_in_leaf=1 num_leaves=8 verbosity=-1`. Datasets are built with
`feature_pre_filter=false`, so boosters on the same data may use different
`min_data_in_leaf` values.

```scheme
(booster-create train
  'learning-rate 0.05 'num-leaves 31 'min-data-in-leaf 20
  'feature-fraction 0.8 'bagging-fraction 0.8 'bagging-freq 1
  'lambda-l2 1.0 'seed 7)
```

For ranking (a cross-section of assets per date, say), use integer relevance
labels 0..30 (or pass `'label-gain`), set a group per date, and pass
`'objective 'lambdarank`.

### Options

- `'num-iteration n` (`predict`, `predict-batch`, `shap-values`, `eval`):
  use only the first `n` iterations; 0, the default, uses all. Pass the best
  iteration found by early stopping.
- `'raw-score #t` (`predict`, `predict-batch`): skip the objective's
  transform (the sigmoid for `binary`, say). SHAP values sum to the raw score.
- `'metric` (`eval`): `"l2"` (mean squared error, the default), `"rmse"`,
  `"l1"`, `"spearman"` (rank correlation of predictions with labels,
  averaged over groups when the dataset has them: a per-date rank IC), or
  `"ndcg@k"` (needs groups; LightGBM's gain 2^label - 1).

Metrics are computed from predictions on the dataset's stored features, so
any dataset works as a validation set; it does not need to share bins with
the training set.

### Learning curves and early stopping

`train!` runs one iteration, so evaluating after each gives training and
validation curves:

```scheme
(define (fit! booster train valid rounds patience)
  ;; Returns (best-iteration . best-validation-l2).
  (let loop ((i 1) (best-i 0) (best #f))
    (if (or (> i rounds) (> (- i best-i) patience))
        (cons best-i best)
        (begin
          (train! booster train)
          (let ((v (eval booster valid)))
            (if (or (not best) (< v best))
                (loop (+ i 1) i v)
                (loop (+ i 1) best-i best)))))))

(define best (fit! booster train valid 500 50))
(predict-batch booster test-rows 'num-iteration (car best))
```

## Usage example

```scheme
(module ml.lightgbm.example
  (import ml.lightgbm)
  (begin
    (define dataset
      (dataset-from-list
        '((1.0 2.0)
          (2.0 1.0))
        '(0.0 1.0)))

    (define booster (booster-create dataset))
    (train! booster dataset)

    (define score (predict booster '(1.0 2.0)))
    (define quality (eval booster dataset))
    (define importance (feature-importance booster))

    (save booster "model-key:demo")
    (define reloaded (load "model-key:demo"))

    (display (list
      'num-trees (num-trees booster)
      'score score
      'quality quality
      'importance importance
      'reloaded-score (predict reloaded '(1.0 2.0))))
    (newline)))
```

Fact-table backed dataset conversion:

```scheme
(module ml.lightgbm.facttable-example
  (import std.fact_table)
  (import ml.lightgbm)
  (begin
    (define ft (make-fact-table 'f1 'f2 'label))
    (fact-table-insert! ft 1.0 2.0 0.0)
    (fact-table-insert! ft 2.0 1.0 1.0)

    (define dataset (dataset-from-facttable ft '(0 1) 2))
    (define booster (booster-create dataset))
    (train! booster dataset)

    (display (predict booster '(1.0 2.0)))
    (newline)))
```

## Build and test

From repo root:

```powershell
cmake -S packages/ml/native/lightgbm -B out/lightgbm-msvc `
  -DETA_LIGHTGBM_FETCH_UPSTREAM=ON `
  -DETA_ETAI_EXECUTABLE="C:/Users/lewis/develop/eta/out/msvc-release/eta/tools/interpreter/etai.exe" `
  -DETA_STDLIB_DIR="C:/Users/lewis/develop/eta/stdlib"
cmake --build out/lightgbm-msvc --config Release
ctest --test-dir out/lightgbm-msvc --output-on-failure
```

Top-level `eta_all` integration:

- `cmake --build <repo-build-dir> --target eta_all` builds `eta_lightgbm`.
- It also stages the host sidecar into `libs/<arch>/...` and refreshes the host
  `sha256` in `eta.toml`.

`ETA_ETAI_EXECUTABLE` should point to a built `etai` binary.
Depending on your local setup, you may also need to provide Boost paths
(`Boost_DIR` / `Boost_INCLUDE_DIR`) at configure time.

To stage the host-built sidecar into `libs/<arch>/` and update the host
`sha256` entry in `eta.toml`:

```powershell
cmake `
  -DPACKAGE_ROOT="C:/Users/lewis/develop/eta/packages/ml/native/lightgbm" `
  -DSIDECAR_BINARY="C:/Users/lewis/develop/eta/out/lightgbm-msvc/Release/eta_lightgbm.dll" `
  -DHOST_TARGET_TRIPLE="x86_64-pc-windows-msvc" `
  -P "C:/Users/lewis/develop/eta/packages/ml/native/lightgbm/cmake/StageLightGBMSidecar.cmake"
```
