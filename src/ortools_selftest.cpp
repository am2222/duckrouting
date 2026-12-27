#include "duckrouting/graph_functions.hpp"

#include "duckdb/common/exception.hpp"

#include "ortools/constraint_solver/routing.h"
#include "ortools/constraint_solver/routing_index_manager.h"
#include "ortools/constraint_solver/routing_parameters.h"

#include <cstdlib>

namespace duckrouting {

namespace {

//! Solves a problem small enough to have a known answer: twenty stops on a
//! line, ten each side of the depot, for two vehicles that carry ten each. The
//! best plan sends one vehicle each way, 20 there and back, for a total of 40.
int64_t SolveKnownProblem() {
	using operations_research::RoutingIndexManager;
	using operations_research::RoutingModel;

	const int stops_per_side = 10;
	const int vehicles = 2;
	RoutingIndexManager manager(1 + 2 * stops_per_side, vehicles, RoutingIndexManager::NodeIndex(0));
	RoutingModel model(manager);

	auto position = [&](int64_t index) -> int64_t {
		const int node = manager.IndexToNode(index).value();
		return node <= stops_per_side ? node : stops_per_side - node;
	};
	const int distance = model.RegisterTransitCallback(
	    [&](int64_t from, int64_t to) -> int64_t { return std::llabs(position(from) - position(to)); });
	const int demand = model.RegisterUnaryTransitCallback(
	    [&](int64_t index) -> int64_t { return manager.IndexToNode(index).value() == 0 ? 0 : 1; });
	model.SetArcCostEvaluatorOfAllVehicles(distance);
	model.AddDimension(demand, 0, stops_per_side, true, "load");

	auto parameters = operations_research::DefaultRoutingSearchParameters();
	parameters.set_local_search_metaheuristic(operations_research::LocalSearchMetaheuristic::GUIDED_LOCAL_SEARCH);
	parameters.mutable_time_limit()->set_seconds(1);
	auto solution = model.SolveWithParameters(parameters);
	if (!solution) {
		throw duckdb::InternalException("duckrouting: OR-Tools found no solution to its self-test");
	}
	return solution->ObjectiveValue();
}

void OrToolsSelftest(duckdb::DataChunk &, duckdb::ExpressionState &, duckdb::Vector &result) {
	result.Reference(duckdb::Value::BIGINT(SolveKnownProblem()), duckdb::count_t(1));
}

} // namespace

duckdb::ScalarFunction GetOrToolsSelftestFunction() {
	return duckdb::ScalarFunction("duckrouting_ortools_selftest", {}, duckdb::LogicalType::BIGINT, OrToolsSelftest);
}

} // namespace duckrouting
