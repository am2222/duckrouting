#pragma once

#include "duckrouting/vrp_solver.hpp"

#include "duckdb.hpp"

#include <string>
#include <vector>

namespace duckrouting {

//! A column a vehicle routing query is read for.
struct VrpColumn {
	const char *name;
	duckdb::LogicalType type;
	bool required;
};

//! Runs `sql` and reads the given columns, one vector per row in the order
//! asked for. An optional column that is absent reads as NULL. A NULL in a
//! required column is an error; `what` names the query in messages.
std::vector<duckdb::vector<duckdb::Value>> LoadVrpRows(duckdb::ClientContext &context, const std::string &sql,
                                                       const char *what, const std::vector<VrpColumn> &columns);

//! A problem, plus the caller's identifier for each of its nodes.
struct VrpInput {
	VrpProblem problem;
	std::vector<int64_t> node_ids;
};

//! pgRouting's pgr_pickDeliver: pickup and delivery pairs over a cost matrix.
VrpInput LoadPickDeliver(duckdb::ClientContext &context, const std::string &orders_sql, const std::string &vehicles_sql,
                         const std::string &matrix_sql, double factor);

//! pgr_pickDeliverEuclidean: the same, with straight lines between coordinates.
//! There are no node identifiers, so `node_ids` only numbers the places.
VrpInput LoadPickDeliverEuclidean(duckdb::ClientContext &context, const std::string &orders_sql,
                                  const std::string &vehicles_sql, double factor);

//! pgr_vrpOneDepot: deliveries that are all loaded at one depot. The orders
//! query also holds the depot, whose window is every vehicle's shift.
VrpInput LoadOneDepot(duckdb::ClientContext &context, const std::string &orders_sql, const std::string &vehicles_sql,
                      const std::string &matrix_sql, int64_t depot_id);

//! duckrouting_vrp: orders that may be one-sided, optional or tied to certain
//! vehicles, and vehicles with their own ends, limits, costs and break.
VrpInput LoadDispatch(duckdb::ClientContext &context, const std::string &orders_sql, const std::string &vehicles_sql,
                      const std::string &matrix_sql, double factor);

} // namespace duckrouting
