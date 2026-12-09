#include "eta/duckdb/duckdb_primitives.h"
#include "eta/duckdb/duckdb_value_helpers.h"

#include "eta/runtime/nanbox.h"
#include "eta/runtime/numeric_value.h"
#include "eta/runtime/types/primitive.h"

#include <duckdb.h>

#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eta::duckdb_sidecar {

namespace {

using PrimitiveArgs = eta::runtime::types::PrimitiveArgs;
using PrimitiveFunc = eta::runtime::types::PrimitiveFunc;
using PrimitiveResult = std::expected<eta::runtime::nanbox::LispVal, eta::runtime::error::RuntimeError>;
using detail::RuntimeBinding;
using detail::internal_error;
using detail::make_eta_cons;
using detail::make_eta_fixnum;
using detail::make_eta_flonum;
using detail::make_eta_string;
using detail::make_eta_symbol;
using detail::require_integer_arg;
using detail::require_string_arg;
using detail::require_symbol_or_string_arg;
using detail::type_error;
using detail::user_error;
using eta::runtime::error::RuntimeError;
using eta::runtime::error::VMError;
using eta::runtime::nanbox::False;
using eta::runtime::nanbox::LispVal;
using eta::runtime::nanbox::Nil;
using eta::runtime::nanbox::Tag;
using eta::runtime::nanbox::True;
using eta::runtime::nanbox::ops::is_boxed;
using eta::runtime::nanbox::ops::tag;

struct ConnectionState {
    bool open{true};
    std::string last_error;
    duckdb_database database{nullptr};
    duckdb_connection connection{nullptr};
};

std::mutex g_state_mutex;
std::int64_t g_next_connection_id = 1;
std::string g_last_error;
std::unordered_map<std::int64_t, ConnectionState> g_connections;
/// The runtime (heap, intern table) of the call in progress on this thread.
/// Each runtime that binds the sidecar gets its own primitives, which set
/// this around the call: a spawned actor's VM has its own heap.
thread_local const RuntimeBinding* t_runtime_binding = nullptr;

void set_last_error_locked(const std::optional<std::int64_t> connection_id,
                           const std::string& message) {
    g_last_error = message;
    if (connection_id.has_value()) {
        auto found = g_connections.find(*connection_id);
        if (found != g_connections.end()) {
            found->second.last_error = message;
        }
    }
}

void clear_last_error_locked(const std::optional<std::int64_t> connection_id) {
    g_last_error.clear();
    if (connection_id.has_value()) {
        auto found = g_connections.find(*connection_id);
        if (found != g_connections.end()) {
            found->second.last_error.clear();
        }
    }
}

[[nodiscard]] std::string runtime_error_message(const RuntimeError& err) {
    return std::visit(
        [](const auto& value) -> std::string {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, VMError>) {
                return value.message;
            } else {
                return "runtime error";
            }
        },
        err);
}

[[nodiscard]] std::expected<RuntimeBinding, RuntimeError> runtime_binding(const char* who) {
    if (t_runtime_binding == nullptr) {
        return std::unexpected(internal_error(
            std::string(who) + ": runtime binding is unavailable"));
    }
    return *t_runtime_binding;
}

[[nodiscard]] std::expected<std::int64_t, RuntimeError> decode_connection_id(
    const LispVal value,
    const char* who,
    const char* arg_label) {
    auto runtime = runtime_binding(who);
    if (!runtime) return std::unexpected(runtime.error());

    auto decoded = require_integer_arg(*runtime, value, who, arg_label);
    if (!decoded) return std::unexpected(decoded.error());
    if (*decoded <= 0) {
        return std::unexpected(type_error(
            std::string(who) + ": " + arg_label + " must be a connection handle"));
    }
    return *decoded;
}

[[nodiscard]] std::string prefixed_error(const char* who, std::string detail) {
    return std::string(who) + ": " + std::move(detail);
}

[[nodiscard]] std::string take_open_error_message(char* open_error) {
    if (open_error == nullptr) return "failed to open DuckDB database";
    const std::string message = open_error[0] == '\0'
        ? std::string("failed to open DuckDB database")
        : std::string(open_error);
    duckdb_free(open_error);
    return message;
}

[[nodiscard]] std::string result_error_message(duckdb_result* result, const char* fallback) {
    if (result == nullptr) return std::string(fallback);
    const char* error = duckdb_result_error(result);
    if (error == nullptr || error[0] == '\0') return std::string(fallback);
    return std::string(error);
}

[[nodiscard]] std::string prepare_error_message(
    const duckdb_prepared_statement statement,
    const char* fallback) {
    if (statement == nullptr) return std::string(fallback);
    const char* error = duckdb_prepare_error(statement);
    if (error == nullptr || error[0] == '\0') return std::string(fallback);
    return std::string(error);
}

void close_connection_handles(ConnectionState& state) {
    if (state.connection != nullptr) {
        duckdb_disconnect(&state.connection);
    }
    if (state.database != nullptr) {
        duckdb_close(&state.database);
    }
    state.open = false;
}

[[nodiscard]] std::expected<void, RuntimeError> bind_query_parameter(
    RuntimeBinding& runtime,
    duckdb_prepared_statement statement,
    const idx_t parameter_index,
    const LispVal value) {
    duckdb_state bind_status = DuckDBError;

    if (value == Nil) {
        bind_status = duckdb_bind_null(statement, parameter_index);
    } else if (value == True || value == False) {
        bind_status = duckdb_bind_boolean(statement, parameter_index, value == True);
    } else {
        const auto numeric = eta::runtime::classify_numeric(value, *runtime.heap);
        if (numeric.is_valid()) {
            if (numeric.is_flonum()) {
                bind_status = duckdb_bind_double(statement, parameter_index, numeric.float_val);
            } else {
                bind_status = duckdb_bind_int64(statement, parameter_index, numeric.int_val);
            }
        } else if (is_boxed(value) && (tag(value) == Tag::String || tag(value) == Tag::Symbol)) {
            std::string label = "parameter " + std::to_string(static_cast<unsigned long long>(parameter_index));
            auto text = require_symbol_or_string_arg(
                runtime,
                value,
                "duckdb-query",
                label.c_str());
            if (!text) return std::unexpected(text.error());
            bind_status = duckdb_bind_varchar(statement, parameter_index, text->c_str());
        } else {
            return std::unexpected(type_error(
                "duckdb-query: query parameters must be nil, booleans, numbers, strings, or symbols"));
        }
    }

    if (bind_status == DuckDBError) {
        return std::unexpected(user_error(prefixed_error(
            "duckdb-query",
            prepare_error_message(statement, "failed to bind query parameter"))));
    }
    return {};
}

[[nodiscard]] std::expected<LispVal, RuntimeError> decode_result_value(
    RuntimeBinding& runtime,
    duckdb_result* result,
    const idx_t column_index,
    const idx_t row_index) {
    if (duckdb_value_is_null(result, column_index, row_index)) return Nil;

    switch (duckdb_column_type(result, column_index)) {
        case DUCKDB_TYPE_BOOLEAN:
            return duckdb_value_boolean(result, column_index, row_index) ? True : False;
        case DUCKDB_TYPE_TINYINT:
            return make_eta_fixnum(runtime, static_cast<std::int64_t>(
                duckdb_value_int8(result, column_index, row_index)));
        case DUCKDB_TYPE_SMALLINT:
            return make_eta_fixnum(runtime, static_cast<std::int64_t>(
                duckdb_value_int16(result, column_index, row_index)));
        case DUCKDB_TYPE_INTEGER:
            return make_eta_fixnum(runtime, static_cast<std::int64_t>(
                duckdb_value_int32(result, column_index, row_index)));
        case DUCKDB_TYPE_BIGINT:
            return make_eta_fixnum(runtime, duckdb_value_int64(result, column_index, row_index));
        case DUCKDB_TYPE_UTINYINT:
            return make_eta_fixnum(runtime, static_cast<std::int64_t>(
                duckdb_value_uint8(result, column_index, row_index)));
        case DUCKDB_TYPE_USMALLINT:
            return make_eta_fixnum(runtime, static_cast<std::int64_t>(
                duckdb_value_uint16(result, column_index, row_index)));
        case DUCKDB_TYPE_UINTEGER:
            return make_eta_fixnum(runtime, static_cast<std::int64_t>(
                duckdb_value_uint32(result, column_index, row_index)));
        case DUCKDB_TYPE_UBIGINT: {
            const std::uint64_t value = duckdb_value_uint64(result, column_index, row_index);
            if (value <= static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())) {
                return make_eta_fixnum(runtime, static_cast<std::int64_t>(value));
            }
            return make_eta_flonum(static_cast<double>(value));
        }
        case DUCKDB_TYPE_FLOAT:
            return make_eta_flonum(static_cast<double>(
                duckdb_value_float(result, column_index, row_index)));
        case DUCKDB_TYPE_DOUBLE:
        case DUCKDB_TYPE_DECIMAL:
            return make_eta_flonum(duckdb_value_double(result, column_index, row_index));
        case DUCKDB_TYPE_SQLNULL:
            return Nil;
        default: {
            char* text = duckdb_value_varchar(result, column_index, row_index);
            if (text == nullptr) {
                return std::unexpected(user_error(
                    "duckdb-query: failed to convert query result value"));
            }
            std::string owned{text};
            duckdb_free(text);
            return make_eta_string(runtime, owned);
        }
    }
}

[[nodiscard]] std::expected<LispVal, RuntimeError> materialize_rows(
    RuntimeBinding& runtime,
    duckdb_result* result) {
    const idx_t row_count = duckdb_row_count(result);
    const idx_t column_count = duckdb_column_count(result);

    LispVal rows = Nil;
    for (idx_t row = row_count; row > 0; --row) {
        LispVal row_value = Nil;
        const idx_t row_index = row - 1;
        for (idx_t column = column_count; column > 0; --column) {
            const idx_t column_index = column - 1;
            const char* name = duckdb_column_name(result, column_index);
            auto key = make_eta_symbol(
                runtime,
                (name != nullptr && name[0] != '\0') ? name : "column");
            if (!key) return std::unexpected(key.error());

            auto value = decode_result_value(runtime, result, column_index, row_index);
            if (!value) return std::unexpected(value.error());

            auto pair = make_eta_cons(runtime, *key, *value);
            if (!pair) return std::unexpected(pair.error());

            auto row_cell = make_eta_cons(runtime, *pair, row_value);
            if (!row_cell) return std::unexpected(row_cell.error());
            row_value = *row_cell;
        }

        auto row_entry = make_eta_cons(runtime, row_value, rows);
        if (!row_entry) return std::unexpected(row_entry.error());
        rows = *row_entry;
    }

    return rows;
}

[[nodiscard]] PrimitiveResult run_simple_query(
    RuntimeBinding& runtime,
    duckdb_connection connection,
    const std::string& sql) {
    duckdb_result result{};
    const duckdb_state status = duckdb_query(connection, sql.c_str(), &result);
    if (status == DuckDBError) {
        const std::string message = prefixed_error(
            "duckdb-query",
            result_error_message(&result, "query failed"));
        duckdb_destroy_result(&result);
        return std::unexpected(user_error(message));
    }

    auto rows = materialize_rows(runtime, &result);
    duckdb_destroy_result(&result);
    if (!rows) return std::unexpected(rows.error());
    return *rows;
}

[[nodiscard]] PrimitiveResult run_prepared_query(
    RuntimeBinding& runtime,
    duckdb_connection connection,
    const std::string& sql,
    const PrimitiveArgs args) {
    duckdb_prepared_statement statement = nullptr;
    if (duckdb_prepare(connection, sql.c_str(), &statement) == DuckDBError) {
        const std::string message = prefixed_error(
            "duckdb-query",
            prepare_error_message(statement, "failed to prepare query"));
        duckdb_destroy_prepare(&statement);
        return std::unexpected(user_error(message));
    }

    const idx_t expected_params = duckdb_nparams(statement);
    const idx_t provided_params = static_cast<idx_t>(args.size() - 2u);
    if (expected_params != provided_params) {
        duckdb_destroy_prepare(&statement);
        return std::unexpected(type_error(
            prefixed_error(
                "duckdb-query",
                "expected " + std::to_string(static_cast<unsigned long long>(expected_params))
                    + " parameters but received "
                    + std::to_string(static_cast<unsigned long long>(provided_params)))));
    }

    for (idx_t i = 0; i < provided_params; ++i) {
        auto bind_result = bind_query_parameter(runtime, statement, i + 1, args[2u + i]);
        if (!bind_result) {
            duckdb_destroy_prepare(&statement);
            return std::unexpected(bind_result.error());
        }
    }

    duckdb_result result{};
    const duckdb_state execute_status = duckdb_execute_prepared(statement, &result);
    if (execute_status == DuckDBError) {
        const std::string message = prefixed_error(
            "duckdb-query",
            result_error_message(&result, "failed to execute prepared query"));
        duckdb_destroy_result(&result);
        duckdb_destroy_prepare(&statement);
        return std::unexpected(user_error(message));
    }

    auto rows = materialize_rows(runtime, &result);
    duckdb_destroy_result(&result);
    duckdb_destroy_prepare(&statement);
    if (!rows) return std::unexpected(rows.error());
    return *rows;
}

PrimitiveResult primitive_open(const PrimitiveArgs args) {
    if (args.size() != 1u) {
        return std::unexpected(type_error("duckdb-open: expected path argument"));
    }

    auto runtime = runtime_binding("duckdb-open");
    if (!runtime) return std::unexpected(runtime.error());
    auto path = require_string_arg(*runtime, args[0], "duckdb-open", "first argument");
    if (!path) return std::unexpected(path.error());

    duckdb_database database = nullptr;
    char* open_error = nullptr;
    const duckdb_state open_status =
        duckdb_open_ext(path->c_str(), &database, nullptr, &open_error);
    if (open_status == DuckDBError || database == nullptr) {
        const std::string message = prefixed_error("duckdb-open", take_open_error_message(open_error));
        const std::lock_guard<std::mutex> guard(g_state_mutex);
        set_last_error_locked(std::nullopt, message);
        return std::unexpected(user_error(message));
    }

    duckdb_connection connection = nullptr;
    if (duckdb_connect(database, &connection) == DuckDBError || connection == nullptr) {
        duckdb_close(&database);
        const std::string message = prefixed_error("duckdb-open", "failed to create DuckDB connection");
        const std::lock_guard<std::mutex> guard(g_state_mutex);
        set_last_error_locked(std::nullopt, message);
        return std::unexpected(user_error(message));
    }

    std::int64_t connection_id = 0;
    {
        const std::lock_guard<std::mutex> guard(g_state_mutex);
        connection_id = g_next_connection_id++;
        g_connections.emplace(
            connection_id,
            ConnectionState{
                .open = true,
                .last_error = {},
                .database = database,
                .connection = connection,
            });
        clear_last_error_locked(connection_id);
    }

    auto boxed = make_eta_fixnum(*runtime, connection_id);
    if (!boxed) {
        const std::lock_guard<std::mutex> guard(g_state_mutex);
        auto found = g_connections.find(connection_id);
        if (found != g_connections.end()) {
            close_connection_handles(found->second);
            g_connections.erase(found);
        }
        return std::unexpected(boxed.error());
    }
    return *boxed;
}

PrimitiveResult primitive_close(const PrimitiveArgs args) {
    if (args.size() != 1u) {
        return std::unexpected(type_error("duckdb-close!: expected connection argument"));
    }

    auto connection_id = decode_connection_id(
        args[0],
        "duckdb-close!",
        "first argument");
    if (!connection_id) return std::unexpected(connection_id.error());

    const std::lock_guard<std::mutex> guard(g_state_mutex);
    auto found = g_connections.find(*connection_id);
    if (found == g_connections.end()) {
        set_last_error_locked(
            std::nullopt,
            "duckdb-close!: unknown connection handle");
        return std::unexpected(type_error("duckdb-close!: unknown connection handle"));
    }

    if (!found->second.open) return False;
    close_connection_handles(found->second);
    clear_last_error_locked(*connection_id);
    return True;
}

PrimitiveResult primitive_exec(const PrimitiveArgs args) {
    if (args.size() != 2u) {
        return std::unexpected(type_error("duckdb-exec: expected connection and SQL"));
    }

    auto connection_id = decode_connection_id(
        args[0],
        "duckdb-exec",
        "first argument");
    if (!connection_id) return std::unexpected(connection_id.error());

    auto runtime = runtime_binding("duckdb-exec");
    if (!runtime) return std::unexpected(runtime.error());
    auto sql = require_string_arg(*runtime, args[1], "duckdb-exec", "second argument");
    if (!sql) return std::unexpected(sql.error());

    const std::lock_guard<std::mutex> guard(g_state_mutex);
    auto found = g_connections.find(*connection_id);
    if (found == g_connections.end()) {
        set_last_error_locked(
            std::nullopt,
            "duckdb-exec: unknown connection handle");
        return std::unexpected(type_error("duckdb-exec: unknown connection handle"));
    }
    if (!found->second.open) {
        set_last_error_locked(
            *connection_id,
            "duckdb-exec: connection is closed");
        return std::unexpected(user_error("duckdb-exec: connection is closed"));
    }

    duckdb_result result{};
    const duckdb_state exec_status = duckdb_query(found->second.connection, sql->c_str(), &result);
    if (exec_status == DuckDBError) {
        const std::string message = prefixed_error(
            "duckdb-exec",
            result_error_message(&result, "statement execution failed"));
        duckdb_destroy_result(&result);
        set_last_error_locked(*connection_id, message);
        return std::unexpected(user_error(message));
    }
    duckdb_destroy_result(&result);

    clear_last_error_locked(*connection_id);
    return True;
}

PrimitiveResult primitive_query(const PrimitiveArgs args) {
    if (args.size() < 2u) {
        return std::unexpected(type_error(
            "duckdb-query: expected connection, SQL, and optional parameters"));
    }

    auto connection_id = decode_connection_id(
        args[0],
        "duckdb-query",
        "first argument");
    if (!connection_id) return std::unexpected(connection_id.error());

    auto runtime = runtime_binding("duckdb-query");
    if (!runtime) return std::unexpected(runtime.error());
    auto sql = require_string_arg(*runtime, args[1], "duckdb-query", "second argument");
    if (!sql) return std::unexpected(sql.error());

    const std::lock_guard<std::mutex> guard(g_state_mutex);
    auto found = g_connections.find(*connection_id);
    if (found == g_connections.end()) {
        set_last_error_locked(
            std::nullopt,
            "duckdb-query: unknown connection handle");
        return std::unexpected(type_error("duckdb-query: unknown connection handle"));
    }
    if (!found->second.open) {
        set_last_error_locked(
            *connection_id,
            "duckdb-query: connection is closed");
        return std::unexpected(user_error("duckdb-query: connection is closed"));
    }

    PrimitiveResult result = std::unexpected(internal_error("duckdb-query: query execution failed"));
    if (args.size() == 2u) {
        result = run_simple_query(*runtime, found->second.connection, *sql);
    } else {
        result = run_prepared_query(*runtime, found->second.connection, *sql, args);
    }

    if (!result) {
        set_last_error_locked(*connection_id, runtime_error_message(result.error()));
        return std::unexpected(result.error());
    }

    clear_last_error_locked(*connection_id);
    return *result;
}

PrimitiveResult primitive_last_error(const PrimitiveArgs args) {
    if (args.size() != 1u) {
        return std::unexpected(type_error(
            "duckdb-last-error: expected connection handle or nil"));
    }

    auto runtime = runtime_binding("duckdb-last-error");
    if (!runtime) return std::unexpected(runtime.error());

    std::string message;
    {
        const std::lock_guard<std::mutex> guard(g_state_mutex);
        if (args[0] == Nil) {
            message = g_last_error;
        } else {
            auto connection_id = decode_connection_id(
                args[0],
                "duckdb-last-error",
                "first argument");
            if (!connection_id) return std::unexpected(connection_id.error());
            auto found = g_connections.find(*connection_id);
            if (found == g_connections.end()) {
                message = g_last_error;
            } else {
                message = found->second.last_error;
            }
        }
    }

    if (message.empty()) return False;
    return make_eta_string(*runtime, message);
}

// ---------------------------------------------------------------------------
// %duckdb-query-columns: a result as one Eta vector per column.
//
// Columns come back as (name type values): the DuckDB type's name, and a
// vector with one entry per row. Numbers of every kind (integers,
// decimals, HUGEINT, FLOAT, DOUBLE) are doubles; BOOLEAN is 1.0 or 0.0;
// VARCHAR is a string; every other type (DATE, TIMESTAMP, ENUM, LIST,
// ...) is its text as DuckDB casts it to VARCHAR; NULL is #f. The query
// is wrapped in those casts only when a column needs one, so a result of
// plain numbers and text is read straight from DuckDB's vectors.
// ---------------------------------------------------------------------------

enum class ColumnRead { Native, AsDouble, AsText };

[[nodiscard]] const char* duckdb_type_name(const duckdb_type type) {
    switch (type) {
        case DUCKDB_TYPE_BOOLEAN: return "BOOLEAN";
        case DUCKDB_TYPE_TINYINT: return "TINYINT";
        case DUCKDB_TYPE_SMALLINT: return "SMALLINT";
        case DUCKDB_TYPE_INTEGER: return "INTEGER";
        case DUCKDB_TYPE_BIGINT: return "BIGINT";
        case DUCKDB_TYPE_UTINYINT: return "UTINYINT";
        case DUCKDB_TYPE_USMALLINT: return "USMALLINT";
        case DUCKDB_TYPE_UINTEGER: return "UINTEGER";
        case DUCKDB_TYPE_UBIGINT: return "UBIGINT";
        case DUCKDB_TYPE_FLOAT: return "FLOAT";
        case DUCKDB_TYPE_DOUBLE: return "DOUBLE";
        case DUCKDB_TYPE_TIMESTAMP: return "TIMESTAMP";
        case DUCKDB_TYPE_DATE: return "DATE";
        case DUCKDB_TYPE_TIME: return "TIME";
        case DUCKDB_TYPE_INTERVAL: return "INTERVAL";
        case DUCKDB_TYPE_HUGEINT: return "HUGEINT";
        case DUCKDB_TYPE_UHUGEINT: return "UHUGEINT";
        case DUCKDB_TYPE_VARCHAR: return "VARCHAR";
        case DUCKDB_TYPE_BLOB: return "BLOB";
        case DUCKDB_TYPE_DECIMAL: return "DECIMAL";
        case DUCKDB_TYPE_TIMESTAMP_S: return "TIMESTAMP_S";
        case DUCKDB_TYPE_TIMESTAMP_MS: return "TIMESTAMP_MS";
        case DUCKDB_TYPE_TIMESTAMP_NS: return "TIMESTAMP_NS";
        case DUCKDB_TYPE_TIMESTAMP_TZ: return "TIMESTAMP WITH TIME ZONE";
        case DUCKDB_TYPE_TIME_TZ: return "TIME WITH TIME ZONE";
        case DUCKDB_TYPE_ENUM: return "ENUM";
        case DUCKDB_TYPE_LIST: return "LIST";
        case DUCKDB_TYPE_STRUCT: return "STRUCT";
        case DUCKDB_TYPE_MAP: return "MAP";
        case DUCKDB_TYPE_ARRAY: return "ARRAY";
        case DUCKDB_TYPE_UUID: return "UUID";
        case DUCKDB_TYPE_UNION: return "UNION";
        case DUCKDB_TYPE_BIT: return "BIT";
        case DUCKDB_TYPE_SQLNULL: return "NULL";
        default: return "OTHER";
    }
}

[[nodiscard]] ColumnRead column_read_for(const duckdb_type type) {
    switch (type) {
        case DUCKDB_TYPE_BOOLEAN:
        case DUCKDB_TYPE_TINYINT:
        case DUCKDB_TYPE_SMALLINT:
        case DUCKDB_TYPE_INTEGER:
        case DUCKDB_TYPE_BIGINT:
        case DUCKDB_TYPE_UTINYINT:
        case DUCKDB_TYPE_USMALLINT:
        case DUCKDB_TYPE_UINTEGER:
        case DUCKDB_TYPE_UBIGINT:
        case DUCKDB_TYPE_FLOAT:
        case DUCKDB_TYPE_DOUBLE:
        case DUCKDB_TYPE_VARCHAR:
        case DUCKDB_TYPE_SQLNULL:
            return ColumnRead::Native;
        case DUCKDB_TYPE_DECIMAL:
        case DUCKDB_TYPE_HUGEINT:
        case DUCKDB_TYPE_UHUGEINT:
            return ColumnRead::AsDouble;
        default:
            return ColumnRead::AsText;
    }
}

/// "name" quoted as a SQL identifier.
[[nodiscard]] std::string quote_identifier(const std::string& name) {
    std::string out = "\"";
    for (const char c : name) {
        if (c == '"') out += "\"\"";
        else out.push_back(c);
    }
    out += "\"";
    return out;
}

struct PreparedColumns {
    duckdb_prepared_statement statement{nullptr};
    std::vector<std::string> names;
    std::vector<duckdb_type> types;
};

void destroy_prepared(PreparedColumns& prepared) {
    if (prepared.statement != nullptr) duckdb_destroy_prepare(&prepared.statement);
    prepared.statement = nullptr;
}

[[nodiscard]] std::expected<PreparedColumns, RuntimeError> prepare_columns(
    duckdb_connection connection,
    const std::string& sql) {
    PreparedColumns prepared;
    if (duckdb_prepare(connection, sql.c_str(), &prepared.statement) == DuckDBError) {
        const std::string message = prefixed_error(
            "duckdb-query-columns",
            prepare_error_message(prepared.statement, "failed to prepare query"));
        destroy_prepared(prepared);
        return std::unexpected(user_error(message));
    }
    const idx_t count = duckdb_prepared_statement_column_count(prepared.statement);
    for (idx_t i = 0; i < count; ++i) {
        const char* name = duckdb_prepared_statement_column_name(prepared.statement, i);
        prepared.names.emplace_back((name != nullptr) ? name : "");
        prepared.types.push_back(duckdb_prepared_statement_column_type(prepared.statement, i));
    }
    return prepared;
}

/// Read one chunk's column `col` into `out` (doubles, strings or #f).
[[nodiscard]] std::expected<void, RuntimeError> read_chunk_column(
    RuntimeBinding& runtime,
    duckdb_data_chunk chunk,
    const idx_t col,
    const duckdb_type type,
    std::vector<LispVal>& out,
    eta::runtime::memory::heap::Heap::ExternalRootFrame& roots) {
    const idx_t size = duckdb_data_chunk_get_size(chunk);
    duckdb_vector vector = duckdb_data_chunk_get_vector(chunk, col);
    void* data = duckdb_vector_get_data(vector);
    uint64_t* validity = duckdb_vector_get_validity(vector);

    const auto number = [&](const double value) -> std::expected<void, RuntimeError> {
        auto encoded = make_eta_flonum(value);
        if (!encoded) return std::unexpected(encoded.error());
        out.push_back(*encoded);
        return {};
    };

    for (idx_t row = 0; row < size; ++row) {
        if (type == DUCKDB_TYPE_SQLNULL || (validity != nullptr && !duckdb_validity_row_is_valid(validity, row))) {
            out.push_back(False);
            continue;
        }
        std::expected<void, RuntimeError> done{};
        switch (type) {
            case DUCKDB_TYPE_BOOLEAN: done = number(static_cast<const bool*>(data)[row] ? 1.0 : 0.0); break;
            case DUCKDB_TYPE_TINYINT: done = number(static_cast<double>(static_cast<const std::int8_t*>(data)[row])); break;
            case DUCKDB_TYPE_SMALLINT: done = number(static_cast<double>(static_cast<const std::int16_t*>(data)[row])); break;
            case DUCKDB_TYPE_INTEGER: done = number(static_cast<double>(static_cast<const std::int32_t*>(data)[row])); break;
            case DUCKDB_TYPE_BIGINT: done = number(static_cast<double>(static_cast<const std::int64_t*>(data)[row])); break;
            case DUCKDB_TYPE_UTINYINT: done = number(static_cast<double>(static_cast<const std::uint8_t*>(data)[row])); break;
            case DUCKDB_TYPE_USMALLINT: done = number(static_cast<double>(static_cast<const std::uint16_t*>(data)[row])); break;
            case DUCKDB_TYPE_UINTEGER: done = number(static_cast<double>(static_cast<const std::uint32_t*>(data)[row])); break;
            case DUCKDB_TYPE_UBIGINT: done = number(static_cast<double>(static_cast<const std::uint64_t*>(data)[row])); break;
            case DUCKDB_TYPE_FLOAT: done = number(static_cast<double>(static_cast<const float*>(data)[row])); break;
            case DUCKDB_TYPE_DOUBLE: done = number(static_cast<const double*>(data)[row]); break;
            case DUCKDB_TYPE_VARCHAR: {
                auto* strings = static_cast<duckdb_string_t*>(data);
                const char* text = duckdb_string_t_data(&strings[row]);
                const std::uint32_t length = duckdb_string_t_length(strings[row]);
                auto value = make_eta_string(runtime, std::string_view(text, length));
                if (!value) return std::unexpected(value.error());
                roots.push(*value);
                out.push_back(*value);
                break;
            }
            default:
                return std::unexpected(internal_error(
                    std::string("duckdb-query-columns: unexpected column type ") + duckdb_type_name(type)));
        }
        if (!done) return std::unexpected(done.error());
    }
    return {};
}

[[nodiscard]] PrimitiveResult run_columns_query(
    RuntimeBinding& runtime,
    duckdb_connection connection,
    const std::string& sql,
    const PrimitiveArgs args) {
    auto first = prepare_columns(connection, sql);
    if (!first) return std::unexpected(first.error());
    PreparedColumns prepared = std::move(*first);

    // The names and types the caller sees are the query's own.
    const std::vector<std::string> names = prepared.names;
    const std::vector<duckdb_type> source_types = prepared.types;

    bool needs_casts = false;
    for (const auto type : source_types) {
        if (column_read_for(type) != ColumnRead::Native) needs_casts = true;
    }
    if (needs_casts) {
        std::string wrapped = "SELECT ";
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (i > 0) wrapped += ", ";
            const std::string column = quote_identifier(names[i]);
            switch (column_read_for(source_types[i])) {
                case ColumnRead::AsDouble: wrapped += "CAST(" + column + " AS DOUBLE) AS " + column; break;
                case ColumnRead::AsText: wrapped += "CAST(" + column + " AS VARCHAR) AS " + column; break;
                default: wrapped += column; break;
            }
        }
        // The original statement may end in ';', which a subquery cannot.
        std::string inner = sql;
        while (!inner.empty() && (inner.back() == ';' || inner.back() == ' ' || inner.back() == '\n'
                                  || inner.back() == '\r' || inner.back() == '\t')) {
            inner.pop_back();
        }
        wrapped += " FROM (" + inner + "\n) AS eta_query_columns";
        destroy_prepared(prepared);
        auto second = prepare_columns(connection, wrapped);
        if (!second) return std::unexpected(second.error());
        prepared = std::move(*second);
    }

    const idx_t provided_params = static_cast<idx_t>(args.size() - 2u);
    const idx_t expected_params = duckdb_nparams(prepared.statement);
    if (expected_params != provided_params) {
        destroy_prepared(prepared);
        return std::unexpected(type_error(prefixed_error(
            "duckdb-query-columns",
            "expected " + std::to_string(static_cast<unsigned long long>(expected_params))
                + " parameters but received " + std::to_string(static_cast<unsigned long long>(provided_params)))));
    }
    for (idx_t i = 0; i < provided_params; ++i) {
        auto bound = bind_query_parameter(runtime, prepared.statement, i + 1, args[2u + i]);
        if (!bound) {
            destroy_prepared(prepared);
            return std::unexpected(bound.error());
        }
    }

    duckdb_result result{};
    if (duckdb_execute_prepared(prepared.statement, &result) == DuckDBError) {
        const std::string message = prefixed_error(
            "duckdb-query-columns", result_error_message(&result, "failed to execute query"));
        duckdb_destroy_result(&result);
        destroy_prepared(prepared);
        return std::unexpected(user_error(message));
    }

    const std::size_t column_count = names.size();
    std::vector<duckdb_type> read_types(column_count);
    for (std::size_t i = 0; i < column_count; ++i) {
        read_types[i] = duckdb_column_type(&result, static_cast<idx_t>(i));
    }

    // Strings and finished vectors are held in `roots` until the result
    // list holds them.
    auto roots = runtime.heap->make_external_root_frame();
    std::vector<std::vector<LispVal>> columns(column_count);
    std::expected<void, RuntimeError> status{};
    while (status) {
        duckdb_data_chunk chunk = duckdb_fetch_chunk(result);
        if (chunk == nullptr) break;
        for (std::size_t i = 0; i < column_count && status; ++i) {
            status = read_chunk_column(runtime, chunk, static_cast<idx_t>(i), read_types[i], columns[i], roots);
        }
        duckdb_destroy_data_chunk(&chunk);
    }
    duckdb_destroy_result(&result);
    destroy_prepared(prepared);
    if (!status) return std::unexpected(status.error());

    std::vector<LispVal> vectors;
    vectors.reserve(column_count);
    for (auto& values : columns) {
        auto vec = eta::runtime::memory::factory::make_vector(*runtime.heap, std::move(values));
        if (!vec) return std::unexpected(vec.error());
        roots.push(*vec);
        vectors.push_back(*vec);
    }

    LispVal out = Nil;
    for (std::size_t k = column_count; k > 0; --k) {
        const std::size_t i = k - 1;
        auto name = make_eta_string(runtime, names[i]);
        if (!name) return std::unexpected(name.error());
        roots.push(*name);
        auto type = make_eta_string(runtime, duckdb_type_name(source_types[i]));
        if (!type) return std::unexpected(type.error());
        roots.push(*type);
        auto tail = make_eta_cons(runtime, vectors[i], Nil);
        if (!tail) return std::unexpected(tail.error());
        roots.push(*tail);
        auto mid = make_eta_cons(runtime, *type, *tail);
        if (!mid) return std::unexpected(mid.error());
        roots.push(*mid);
        auto entry = make_eta_cons(runtime, *name, *mid);
        if (!entry) return std::unexpected(entry.error());
        roots.push(*entry);
        auto cell = make_eta_cons(runtime, *entry, out);
        if (!cell) return std::unexpected(cell.error());
        roots.push(*cell);
        out = *cell;
    }
    return out;
}

PrimitiveResult primitive_query_columns(const PrimitiveArgs args) {
    if (args.size() < 2u) {
        return std::unexpected(type_error(
            "duckdb-query-columns: expected connection, SQL, and optional parameters"));
    }
    auto connection_id = decode_connection_id(args[0], "duckdb-query-columns", "first argument");
    if (!connection_id) return std::unexpected(connection_id.error());

    auto runtime = runtime_binding("duckdb-query-columns");
    if (!runtime) return std::unexpected(runtime.error());
    auto sql = require_string_arg(*runtime, args[1], "duckdb-query-columns", "second argument");
    if (!sql) return std::unexpected(sql.error());

    const std::lock_guard<std::mutex> guard(g_state_mutex);
    auto found = g_connections.find(*connection_id);
    if (found == g_connections.end()) {
        set_last_error_locked(std::nullopt, "duckdb-query-columns: unknown connection handle");
        return std::unexpected(type_error("duckdb-query-columns: unknown connection handle"));
    }
    if (!found->second.open) {
        set_last_error_locked(*connection_id, "duckdb-query-columns: connection is closed");
        return std::unexpected(user_error("duckdb-query-columns: connection is closed"));
    }

    auto result = run_columns_query(*runtime, found->second.connection, *sql, args);
    if (!result) {
        set_last_error_locked(*connection_id, runtime_error_message(result.error()));
        return std::unexpected(result.error());
    }
    clear_last_error_locked(*connection_id);
    return *result;
}

/// One runtime's primitives: each call runs with that runtime's binding.
struct BoundPrimitives {
    PrimitiveFunc open;
    PrimitiveFunc close;
    PrimitiveFunc exec;
    PrimitiveFunc query;
    PrimitiveFunc query_columns;
    PrimitiveFunc last_error;
};

/// Keyed by runtime context, and kept only for a host that copies the
/// callables after the entrypoint returns (no copies_callables_on_register):
/// a later runtime at the same address (an actor VM that has since exited)
/// replaces it.
std::mutex g_bound_mutex;
std::unordered_map<const void*, std::unique_ptr<BoundPrimitives>> g_bound;

[[nodiscard]] PrimitiveFunc bind_to(const RuntimeBinding binding, PrimitiveResult (*fn)(PrimitiveArgs)) {
    return [binding, fn](const PrimitiveArgs args) -> PrimitiveResult {
        const RuntimeBinding* saved = t_runtime_binding;
        t_runtime_binding = &binding;
        auto result = fn(args);
        t_runtime_binding = saved;
        return result;
    };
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

int register_duckdb_primitives(const EtaNativeApiV1* api) {
    if (api == nullptr || api->register_primitive == nullptr) {
        if (api != nullptr && api->report_error != nullptr) {
            api->report_error(
                api->user_data,
                "duckdb sidecar requires register_primitive callback support");
        }
        return ETA_NATIVE_STATUS_ERROR;
    }

    auto runtime = detail::runtime_binding_from_api(api, "duckdb sidecar");
    if (!runtime) {
        if (api->report_error != nullptr) {
            const std::string message = runtime_error_message(runtime.error());
            api->report_error(api->user_data, message.c_str());
        }
        return ETA_NATIVE_STATUS_ERROR;
    }

    /// Connections are shared by every runtime in the process and stay open
    /// when another runtime binds the sidecar.
    BoundPrimitives* bound = nullptr;
    {
        const std::lock_guard<std::mutex> guard(g_bound_mutex);
        auto batch = std::make_unique<BoundPrimitives>();
        batch->open = bind_to(*runtime, &primitive_open);
        batch->close = bind_to(*runtime, &primitive_close);
        batch->exec = bind_to(*runtime, &primitive_exec);
        batch->query = bind_to(*runtime, &primitive_query);
        batch->query_columns = bind_to(*runtime, &primitive_query_columns);
        batch->last_error = bind_to(*runtime, &primitive_last_error);
        bound = batch.get();
        g_bound.insert_or_assign(api->runtime_context, std::move(batch));
    }

    if (register_one(api, "%duckdb-open", 1u, 0u, static_cast<void*>(&bound->open))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(api, "%duckdb-close!", 1u, 0u, static_cast<void*>(&bound->close))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(api, "%duckdb-exec", 2u, 0u, static_cast<void*>(&bound->exec))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(api, "%duckdb-query", 2u, 1u, static_cast<void*>(&bound->query))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(api, "%duckdb-query-columns", 2u, 1u, static_cast<void*>(&bound->query_columns))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (register_one(
            api,
            "%duckdb-last-error",
            1u,
            0u,
            static_cast<void*>(&bound->last_error))
        != ETA_NATIVE_STATUS_OK) {
        return ETA_NATIVE_STATUS_ERROR;
    }

    if (ETA_NATIVE_API_V1_HAS_FIELD(api, copies_callables_on_register)
        && api->copies_callables_on_register != 0) {
        /// The host copied each callable as it was registered: keep nothing.
        const std::lock_guard<std::mutex> guard(g_bound_mutex);
        g_bound.erase(api->runtime_context);
    }
    return ETA_NATIVE_STATUS_OK;
}

} // namespace eta::duckdb_sidecar
