#include "duckrouting/graph_functions.hpp"
#include "duckrouting/options.hpp"
#include "duckrouting/vrp_input.hpp"
#include "duckrouting/vrp_solver.hpp"

#include "duckdb/common/exception.hpp"

#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace duckrouting {

namespace {

using duckdb::BinderException;
using duckdb::ClientContext;
using duckdb::DataChunk;
using duckdb::FunctionData;
using duckdb::GlobalTableFunctionState;
using duckdb::idx_t;
using duckdb::LogicalType;
using duckdb::TableFunction;
using duckdb::TableFunctionBindInput;
using duckdb::TableFunctionInitInput;
using duckdb::TableFunctionInput;
using duckdb::TableFunctionSet;
using duckdb::Value;

using Row = std::vector<Value>;

struct VrpBindData : public duckdb::TableFunctionData {
	//! The queries, in the order the function takes them.
	std::vector<std::string> queries;
	int64_t depot_id = 0;
	double factor = 1;
	VrpOptions options;
};

struct VrpGlobalState : public GlobalTableFunctionState {
	std::vector<Row> rows;
	idx_t offset = 0;

	idx_t MaxThreads() const override {
		return 1;
	}
};

Value Whole(size_t value) {
	return Value::BIGINT(static_cast<int64_t>(value));
}

//! Reads the arguments every function here shares: queries, then options.
duckdb::unique_ptr<VrpBindData> BindArguments(TableFunctionBindInput &input) {
	auto bind_data = duckdb::make_uniq<VrpBindData>();
	for (auto &argument : input.inputs) {
		if (argument.IsNull()) {
			throw BinderException("duckrouting: the arguments must not be NULL");
		}
		if (argument.type().id() == duckdb::LogicalTypeId::VARCHAR) {
			bind_data->queries.push_back(argument.GetValue<std::string>());
		} else {
			bind_data->depot_id = argument.GetValue<int64_t>();
		}
	}
	for (auto &parameter : input.named_parameters) {
		if (parameter.second.IsNull()) {
			throw BinderException("duckrouting: '%s' must not be NULL", parameter.first.c_str());
		}
		const double value = parameter.second.GetValue<double>();
		if (!std::isfinite(value) || value <= 0) {
			throw BinderException("duckrouting: '%s' must be a number above 0", parameter.first.c_str());
		}
		if (parameter.first == "factor") {
			bind_data->factor = value;
		} else if (parameter.first == "time_limit") {
			bind_data->options.has_time_limit = true;
			bind_data->options.time_limit = value;
		}
	}
	return bind_data;
}

VrpPlan Solve(ClientContext &context, const VrpProblem &problem, VrpOptions options) {
	options.interrupted = [&context]() {
		return context.IsInterrupted();
	};
	return SolveVrp(problem, options);
}

void VrpScan(ClientContext &, TableFunctionInput &data, DataChunk &output) {
	auto &state = data.global_state->Cast<VrpGlobalState>();
	const idx_t count = duckdb::MinValue<idx_t>(STANDARD_VECTOR_SIZE, state.rows.size() - state.offset);
	output.SetCardinality(count);
	for (idx_t i = 0; i < count; i++) {
		auto &row = state.rows[state.offset + i];
		for (idx_t col = 0; col < row.size(); col++) {
			output.SetValue(col, i, row[col]);
		}
	}
	state.offset += count;
}

// ---------------------------------------------------------------------------
// duckrouting_pick_deliver
// ---------------------------------------------------------------------------

//! pgRouting's numbers for what happens at a stop.
int64_t StopType(StopKind kind) {
	switch (kind) {
	case StopKind::Start:
		return 1;
	case StopKind::Pickup:
		return 2;
	case StopKind::Delivery:
		return 3;
	case StopKind::End:
		return 6;
	default:
		throw duckdb::InternalException("duckrouting: this kind of stop has no pgRouting number");
	}
}

template <bool Euclidean>
duckdb::unique_ptr<FunctionData> PickDeliverBind(ClientContext &, TableFunctionBindInput &input,
                                                 duckdb::vector<LogicalType> &return_types,
                                                 duckdb::vector<duckdb::Identifier> &names) {
	names = {"seq",   "vehicle_seq", "vehicle_id",   "stop_seq",  "stop_type",    "stop_id",       "order_id",
	         "cargo", "travel_time", "arrival_time", "wait_time", "service_time", "departure_time"};
	return_types.assign(7, LogicalType::BIGINT);
	return_types.resize(names.size(), LogicalType::DOUBLE);
	if (Euclidean) {
		// There is no stop_id to report when places are only coordinates.
		names.erase_at(5);
		return_types.erase_at(5);
	}
	return std::move(BindArguments(input));
}

//! One row per stop, then pgRouting's summary row.
std::vector<Row> PickDeliverRows(const VrpInput &input, const VrpPlan &plan) {
	std::vector<Row> rows;
	double travel = 0;
	double wait = 0;
	double service = 0;
	for (size_t r = 0; r < plan.routes.size(); r++) {
		auto &route = plan.routes[r];
		for (size_t s = 0; s < route.stops.size(); s++) {
			auto &stop = route.stops[s];
			travel += stop.travel_time;
			wait += stop.wait_time;
			service += stop.service_time;
			rows.push_back(
			    {Whole(rows.size() + 1), Whole(r + 1), Value::BIGINT(input.problem.vehicles[route.vehicle].id),
			     Whole(s + 1), Value::BIGINT(StopType(stop.kind)), Value::BIGINT(input.node_ids[stop.node]),
			     Value::BIGINT(stop.has_order ? input.problem.orders[stop.order].id : -1), Value::DOUBLE(stop.cargo),
			     Value::DOUBLE(stop.travel_time), Value::DOUBLE(stop.arrival_time), Value::DOUBLE(stop.wait_time),
			     Value::DOUBLE(stop.service_time), Value::DOUBLE(stop.departure_time)});
		}
	}
	// vehicle_id and stop_seq count broken capacity and time limits here. A
	// plan that breaks any is never returned.
	rows.push_back({Whole(rows.size() + 1), Value::BIGINT(-2), Value::BIGINT(0), Value::BIGINT(0), Value::BIGINT(-1),
	                Value::BIGINT(-1), Value::BIGINT(-1), Value::DOUBLE(-1), Value::DOUBLE(travel), Value::DOUBLE(-1),
	                Value::DOUBLE(wait), Value::DOUBLE(service), Value::DOUBLE(travel + wait + service)});
	return rows;
}

template <bool Euclidean>
duckdb::unique_ptr<GlobalTableFunctionState> PickDeliverInit(ClientContext &context, TableFunctionInitInput &init) {
	auto &bind_data = init.bind_data->Cast<VrpBindData>();
	auto state = duckdb::make_uniq<VrpGlobalState>();
	auto &queries = bind_data.queries;
	const auto input = Euclidean ? LoadPickDeliverEuclidean(context, queries[0], queries[1], bind_data.factor)
	                             : LoadPickDeliver(context, queries[0], queries[1], queries[2], bind_data.factor);
	state->rows = PickDeliverRows(input, Solve(context, input.problem, bind_data.options));
	if (Euclidean) {
		for (auto &row : state->rows) {
			row.erase(row.begin() + 5);
		}
	}
	return std::move(state);
}

template <bool Euclidean>
TableFunctionSet PickDeliverSet(const char *name) {
	TableFunctionSet set(name);
	duckdb::vector<LogicalType> arguments(Euclidean ? 2 : 3, LogicalType::VARCHAR);
	TableFunction function(arguments, VrpScan, PickDeliverBind<Euclidean>, PickDeliverInit<Euclidean>);
	AddNamedParameter(function, "factor", LogicalType::DOUBLE);
	AddNamedParameter(function, "time_limit", LogicalType::DOUBLE);
	set.AddFunction(function);
	return set;
}

// ---------------------------------------------------------------------------
// duckrouting_vrp_one_depot
// ---------------------------------------------------------------------------

duckdb::unique_ptr<FunctionData> OneDepotBind(ClientContext &, TableFunctionBindInput &input,
                                              duckdb::vector<LogicalType> &return_types,
                                              duckdb::vector<duckdb::Identifier> &names) {
	names = {"oid", "opos", "vid", "tarrival", "tdepart"};
	return_types = {LogicalType::BIGINT, LogicalType::BIGINT, LogicalType::BIGINT, LogicalType::DOUBLE,
	                LogicalType::DOUBLE};
	return std::move(BindArguments(input));
}

//! pgRouting lists each order twice, once when it is loaded at the depot and
//! once when it is delivered, and ends with the total time.
std::vector<Row> OneDepotRows(const VrpInput &input, const VrpPlan &plan) {
	std::vector<Row> rows;
	double total = 0;
	for (auto &route : plan.routes) {
		const int64_t vehicle = input.problem.vehicles[route.vehicle].id;
		int64_t position = 0;
		auto add = [&](int64_t order, double arrival, double departure) {
			rows.push_back({Value::BIGINT(order), Value::BIGINT(++position), Value::BIGINT(vehicle),
			                Value::DOUBLE(arrival), Value::DOUBLE(departure)});
		};
		auto &start = route.stops.front();
		const double opens = start.arrival_time + start.wait_time;
		add(-1, start.arrival_time, opens);
		for (auto &stop : route.stops) {
			if (stop.has_order) {
				add(input.problem.orders[stop.order].id, opens, start.departure_time);
			}
		}
		for (auto &stop : route.stops) {
			if (stop.has_order) {
				add(input.problem.orders[stop.order].id, stop.arrival_time, stop.departure_time);
			}
		}
		auto &end = route.stops.back();
		add(-1, end.arrival_time, end.departure_time);
		total += end.departure_time;
	}
	rows.push_back({Value::BIGINT(-1), Value::BIGINT(0), Value::BIGINT(0), Value::DOUBLE(-1), Value::DOUBLE(total)});
	return rows;
}

duckdb::unique_ptr<GlobalTableFunctionState> OneDepotInit(ClientContext &context, TableFunctionInitInput &init) {
	auto &bind_data = init.bind_data->Cast<VrpBindData>();
	auto &queries = bind_data.queries;
	auto state = duckdb::make_uniq<VrpGlobalState>();
	const auto input = LoadOneDepot(context, queries[0], queries[1], queries[2], bind_data.depot_id);
	state->rows = OneDepotRows(input, Solve(context, input.problem, bind_data.options));
	return std::move(state);
}

// ---------------------------------------------------------------------------
// duckrouting_vrp
// ---------------------------------------------------------------------------

const char *StopName(StopKind kind) {
	switch (kind) {
	case StopKind::Start:
		return "start";
	case StopKind::Pickup:
		return "pickup";
	case StopKind::Delivery:
		return "delivery";
	case StopKind::Break:
		return "break";
	default:
		return "end";
	}
}

duckdb::unique_ptr<FunctionData> DispatchBind(ClientContext &, TableFunctionBindInput &input,
                                              duckdb::vector<LogicalType> &return_types,
                                              duckdb::vector<duckdb::Identifier> &names) {
	names = {"seq",  "vehicle_id",  "stop_seq",     "stop_type", "node_id",      "order_id",      "cargo",
	         "cost", "travel_time", "arrival_time", "wait_time", "service_time", "departure_time"};
	return_types.assign(6, LogicalType::BIGINT);
	return_types[3] = LogicalType::VARCHAR;
	return_types.resize(names.size(), LogicalType::DOUBLE);
	return std::move(BindArguments(input));
}

//! One row per stop, then the orders that were left out.
std::vector<Row> DispatchRows(const VrpInput &input, const VrpPlan &plan) {
	std::vector<Row> rows;
	const Value nothing(LogicalType::BIGINT);
	const Value no_number(LogicalType::DOUBLE);
	for (auto &route : plan.routes) {
		for (size_t s = 0; s < route.stops.size(); s++) {
			auto &stop = route.stops[s];
			rows.push_back({Whole(rows.size() + 1), Value::BIGINT(input.problem.vehicles[route.vehicle].id),
			                Whole(s + 1), Value(StopName(stop.kind)),
			                stop.has_node ? Value::BIGINT(input.node_ids[stop.node]) : nothing,
			                stop.has_order ? Value::BIGINT(input.problem.orders[stop.order].id) : nothing,
			                Value::DOUBLE(stop.cargo), Value::DOUBLE(stop.cost), Value::DOUBLE(stop.travel_time),
			                Value::DOUBLE(stop.arrival_time), Value::DOUBLE(stop.wait_time),
			                Value::DOUBLE(stop.service_time), Value::DOUBLE(stop.departure_time)});
		}
	}
	for (size_t index : plan.unassigned) {
		auto &order = input.problem.orders[index];
		rows.push_back({Whole(rows.size() + 1), nothing, nothing, Value("unassigned"), nothing, Value::BIGINT(order.id),
		                no_number, Value::DOUBLE(order.penalty), no_number, no_number, no_number, no_number,
		                no_number});
	}
	return rows;
}

duckdb::unique_ptr<GlobalTableFunctionState> DispatchInit(ClientContext &context, TableFunctionInitInput &init) {
	auto &bind_data = init.bind_data->Cast<VrpBindData>();
	auto &queries = bind_data.queries;
	auto state = duckdb::make_uniq<VrpGlobalState>();
	const auto input = LoadDispatch(context, queries[0], queries[1], queries[2], bind_data.factor);
	state->rows = DispatchRows(input, Solve(context, input.problem, bind_data.options));
	return std::move(state);
}

} // namespace

TableFunctionSet GetPickDeliverFunction() {
	return PickDeliverSet<false>("duckrouting_pick_deliver");
}

TableFunctionSet GetPickDeliverEuclideanFunction() {
	return PickDeliverSet<true>("duckrouting_pick_deliver_euclidean");
}

TableFunctionSet GetVrpOneDepotFunction() {
	TableFunctionSet set("duckrouting_vrp_one_depot");
	TableFunction function({LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::BIGINT},
	                       VrpScan, OneDepotBind, OneDepotInit);
	AddNamedParameter(function, "time_limit", LogicalType::DOUBLE);
	set.AddFunction(function);
	return set;
}

TableFunctionSet GetVrpFunction() {
	TableFunctionSet set("duckrouting_vrp");
	TableFunction function({LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR}, VrpScan, DispatchBind,
	                       DispatchInit);
	AddNamedParameter(function, "factor", LogicalType::DOUBLE);
	AddNamedParameter(function, "time_limit", LogicalType::DOUBLE);
	set.AddFunction(function);
	return set;
}

} // namespace duckrouting
