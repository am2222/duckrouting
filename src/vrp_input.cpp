#include "duckrouting/vrp_input.hpp"

#include "duckrouting/edges.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/main/connection.hpp"
#include "duckdb/main/database.hpp"
#include "duckdb/main/prepared_statement.hpp"

#include <cmath>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace duckrouting {

using duckdb::BinderException;
using duckdb::ClientContext;
using duckdb::InvalidInputException;
using duckdb::LogicalType;
using duckdb::Value;

std::vector<duckdb::vector<Value>> LoadVrpRows(ClientContext &context, const std::string &sql, const char *what,
                                               const std::vector<VrpColumn> &columns) {
	duckdb::Connection connection(duckdb::DatabaseInstance::GetDatabase(context));

	auto prepared = connection.Prepare("SELECT * FROM (" + sql + ") AS __duckrouting_input");
	if (prepared->HasError()) {
		throw BinderException("duckrouting: could not prepare the %s query: %s", what, prepared->GetError());
	}
	const auto &names = prepared->GetNames();
	std::string projection;
	for (auto &column : columns) {
		bool found = false;
		for (auto &name : names) {
			found = found || name == column.name;
		}
		if (!found && column.required) {
			throw BinderException("duckrouting: the %s query must expose a '%s' column", what, column.name);
		}
		projection += projection.empty() ? "" : ", ";
		projection += std::string("CAST(") + (found ? column.name : "NULL") + " AS " + column.type.ToString() + ")";
	}

	auto result = connection.Query("SELECT " + projection + " FROM (" + sql + ") AS __duckrouting_input");
	if (result->HasError()) {
		throw InvalidInputException("duckrouting: the %s query failed: %s", what, result->GetError());
	}

	std::vector<duckdb::vector<Value>> rows;
	while (true) {
		auto chunk = result->Fetch();
		if (!chunk || chunk->size() == 0) {
			break;
		}
		for (duckdb::idx_t row = 0; row < chunk->size(); row++) {
			duckdb::vector<Value> values;
			for (duckdb::idx_t col = 0; col < columns.size(); col++) {
				values.push_back(chunk->GetValue(col, row));
				if (columns[col].required && values.back().IsNull()) {
					throw InvalidInputException("duckrouting: row %llu of the %s query has NULL in '%s'",
					                            static_cast<unsigned long long>(rows.size() + 1), what,
					                            columns[col].name);
				}
			}
			rows.push_back(std::move(values));
		}
	}
	return rows;
}

namespace {

//! Reads the cells of one row by column name, checking them on the way.
class RowReader {
public:
	RowReader(const char *kind_p, const std::vector<VrpColumn> &columns_p, const duckdb::vector<Value> &row_p)
	    : kind(kind_p), columns(columns_p), row(row_p), id(Cell(columns_p[0].name).GetValue<int64_t>()) {
	}

	bool Has(const char *name) const {
		return !Cell(name).IsNull();
	}

	int64_t Id() const {
		return id;
	}

	const Value &Raw(const char *name) const {
		return Cell(name);
	}

	int64_t Integer(const char *name) const {
		return Cell(name).GetValue<int64_t>();
	}

	//! A finite number, or `fallback` for NULL.
	double Number(const char *name, double fallback = 0) const {
		auto &cell = Cell(name);
		if (cell.IsNull()) {
			return fallback;
		}
		const double value = cell.GetValue<double>();
		if (!std::isfinite(value)) {
			Fail(name, "must be a finite number");
		}
		return value;
	}

	//! A number that cannot be below zero, which is all but coordinates.
	double Amount(const char *name, double fallback = 0) const {
		const double value = Number(name, fallback);
		if (value < 0) {
			Fail(name, "must not be negative");
		}
		return value;
	}

	void CheckWindow(const VrpStop &stop, const char *where) const {
		if (stop.close < stop.open) {
			throw InvalidInputException("duckrouting: %s %lld: the %s closes before it opens", kind,
			                            static_cast<long long>(id), where);
		}
	}

	[[noreturn]] void Fail(const char *name, const char *problem) const {
		throw InvalidInputException("duckrouting: %s %lld: '%s' %s", kind, static_cast<long long>(id), name, problem);
	}

private:
	const char *kind;
	const std::vector<VrpColumn> &columns;
	const duckdb::vector<Value> &row;
	int64_t id;

	const Value &Cell(const char *name) const {
		for (size_t i = 0; i < columns.size(); i++) {
			if (std::string(columns[i].name) == name) {
				return row[i];
			}
		}
		throw duckdb::InternalException("duckrouting: vehicle routing never asked for column '%s'", name);
	}
};

//! Throws when an id comes up twice.
class UniqueIds {
public:
	explicit UniqueIds(const char *what_p) : what(what_p) {
	}

	void Add(int64_t id) {
		if (!seen.insert(id).second) {
			throw InvalidInputException("duckrouting: the %s query has duplicate id %lld", what,
			                            static_cast<long long>(id));
		}
	}

private:
	const char *what;
	std::unordered_set<int64_t> seen;
};

//! Numbers the places a problem uses, in the order they come up.
class NodeNumbers {
public:
	explicit NodeNumbers(std::vector<int64_t> &ids_p) : ids(ids_p) {
	}

	size_t Of(int64_t id) {
		auto entry = numbers.emplace(id, ids.size());
		if (entry.second) {
			ids.push_back(id);
		}
		return entry.first->second;
	}

	bool Find(int64_t id, size_t &number) const {
		auto entry = numbers.find(id);
		if (entry == numbers.end()) {
			return false;
		}
		number = entry->second;
		return true;
	}

private:
	std::vector<int64_t> &ids;
	std::unordered_map<int64_t, size_t> numbers;
};

//! A leg of the matrix: what it costs and how long it takes.
struct Leg {
	int64_t start;
	int64_t end;
	double cost;
	double travel_time;
};

//! Fills the problem's matrices with the legs between the nodes it uses. A
//! pair with no leg stays unreachable, and the cheapest of several is kept.
void FillMatrix(VrpInput &input, const NodeNumbers &nodes, const std::vector<Leg> &legs) {
	auto &problem = input.problem;
	const size_t n = input.node_ids.size();
	problem.node_count = n;
	problem.cost.assign(n * n, kNoLimit);
	problem.travel_time.assign(n * n, kNoLimit);
	for (size_t i = 0; i < n; i++) {
		problem.cost[i * n + i] = 0;
		problem.travel_time[i * n + i] = 0;
	}
	std::vector<bool> known(n, n == 1);
	for (auto &leg : legs) {
		if (!std::isfinite(leg.cost) || leg.cost < 0) {
			throw InvalidInputException(
			    "duckrouting: the matrix has a negative or non-finite agg_cost from %lld to %lld",
			    static_cast<long long>(leg.start), static_cast<long long>(leg.end));
		}
		size_t from = 0;
		size_t to = 0;
		const bool has_from = nodes.Find(leg.start, from);
		const bool has_to = nodes.Find(leg.end, to);
		if (has_from) {
			known[from] = true;
		}
		if (has_to) {
			known[to] = true;
		}
		if (has_from && has_to && from != to && leg.cost < problem.cost[from * n + to]) {
			problem.cost[from * n + to] = leg.cost;
			problem.travel_time[from * n + to] = leg.travel_time;
		}
	}
	// An optional order at such a place is left out like any other that cannot
	// be reached. For the rest it is most likely a mistake.
	std::vector<bool> needed(n, false);
	for (auto &vehicle : problem.vehicles) {
		needed[vehicle.start.node] = true;
		needed[vehicle.open_ended ? vehicle.start.node : vehicle.end.node] = true;
	}
	for (auto &order : problem.orders) {
		if (!order.optional) {
			needed[order.has_pickup ? order.pickup.node : order.delivery.node] = true;
			needed[order.has_delivery ? order.delivery.node : order.pickup.node] = true;
		}
	}
	for (size_t i = 0; i < n; i++) {
		if (needed[i] && !known[i]) {
			throw InvalidInputException("duckrouting: node %lld is not in the matrix",
			                            static_cast<long long>(input.node_ids[i]));
		}
	}
}

//! Reads a matrix that may give a travel_time of its own beside agg_cost.
//! Matrices are large, so this skips the row-by-row Values of LoadVrpRows.
std::vector<Leg> LoadLegs(ClientContext &context, const std::string &sql, double factor) {
	duckdb::Connection connection(duckdb::DatabaseInstance::GetDatabase(context));
	auto prepared = connection.Prepare("SELECT * FROM (" + sql + ") AS __duckrouting_matrix");
	if (prepared->HasError()) {
		throw BinderException("duckrouting: could not prepare the matrix query: %s", prepared->GetError());
	}
	bool timed = false;
	for (auto &name : prepared->GetNames()) {
		timed = timed || name == "travel_time";
	}
	std::vector<Leg> legs;
	if (!timed) {
		for (auto &cell : LoadCostMatrix(context, sql)) {
			legs.push_back(Leg {cell.start_vid, cell.end_vid, cell.agg_cost, cell.agg_cost * factor});
		}
		return legs;
	}

	auto result = connection.Query("SELECT CAST(start_vid AS BIGINT), CAST(end_vid AS BIGINT), CAST(agg_cost AS "
	                               "DOUBLE), CAST(travel_time AS DOUBLE) FROM (" +
	                               sql + ") AS __duckrouting_matrix");
	if (result->HasError()) {
		throw InvalidInputException("duckrouting: the matrix query failed: %s", result->GetError());
	}
	while (true) {
		auto chunk = result->Fetch();
		if (!chunk || chunk->size() == 0) {
			break;
		}
		chunk->Flatten();
		auto starts = duckdb::FlatVector::GetData<int64_t>(chunk->data[0]);
		auto ends = duckdb::FlatVector::GetData<int64_t>(chunk->data[1]);
		auto costs = duckdb::FlatVector::GetData<double>(chunk->data[2]);
		auto times = duckdb::FlatVector::GetData<double>(chunk->data[3]);
		for (duckdb::idx_t row = 0; row < chunk->size(); row++) {
			for (duckdb::idx_t col = 0; col < 3; col++) {
				if (!duckdb::FlatVector::Validity(chunk->data[col]).RowIsValid(row)) {
					throw InvalidInputException(
					    "duckrouting: the matrix query returned NULL in start_vid, end_vid or agg_cost");
				}
			}
			const bool has_time = duckdb::FlatVector::Validity(chunk->data[3]).RowIsValid(row);
			const double time = has_time ? times[row] : costs[row] * factor;
			if (has_time && (!std::isfinite(time) || time < 0)) {
				throw InvalidInputException(
				    "duckrouting: the matrix has a negative or non-finite travel_time from %lld to %lld",
				    static_cast<long long>(starts[row]), static_cast<long long>(ends[row]));
			}
			legs.push_back(Leg {starts[row], ends[row], costs[row], time});
		}
	}
	return legs;
}

const LogicalType INTEGER_TYPE = LogicalType::BIGINT;
const LogicalType NUMBER_TYPE = LogicalType::DOUBLE;

//! The columns pgRouting's two pickup and delivery functions share.
std::vector<VrpColumn> PairedOrderColumns() {
	return {{"id", INTEGER_TYPE, true},     {"demand", NUMBER_TYPE, true},     {"p_open", NUMBER_TYPE, true},
	        {"p_close", NUMBER_TYPE, true}, {"p_service", NUMBER_TYPE, false}, {"d_open", NUMBER_TYPE, true},
	        {"d_close", NUMBER_TYPE, true}, {"d_service", NUMBER_TYPE, false}};
}

std::vector<VrpColumn> PairedVehicleColumns() {
	return {
	    {"id", INTEGER_TYPE, true},         {"capacity", NUMBER_TYPE, true},       {"start_open", NUMBER_TYPE, true},
	    {"start_close", NUMBER_TYPE, true}, {"start_service", NUMBER_TYPE, false}, {"end_open", NUMBER_TYPE, false},
	    {"end_close", NUMBER_TYPE, false},  {"end_service", NUMBER_TYPE, false}};
}

VrpOrder ReadPairedOrder(const RowReader &row) {
	VrpOrder order;
	order.id = row.Id();
	order.demand = row.Amount("demand");
	order.has_pickup = true;
	order.has_delivery = true;
	order.pickup.open = row.Amount("p_open");
	order.pickup.close = row.Amount("p_close");
	order.pickup.service = row.Amount("p_service");
	order.delivery.open = row.Amount("d_open");
	order.delivery.close = row.Amount("d_close");
	order.delivery.service = row.Amount("d_service");
	row.CheckWindow(order.pickup, "pickup");
	row.CheckWindow(order.delivery, "delivery");
	return order;
}

VrpVehicle ReadPairedVehicle(const RowReader &row) {
	VrpVehicle vehicle;
	vehicle.id = row.Id();
	vehicle.capacity = row.Amount("capacity");
	vehicle.start.open = row.Amount("start_open");
	vehicle.start.close = row.Amount("start_close");
	vehicle.start.service = row.Amount("start_service");
	vehicle.end.open = row.Amount("end_open", vehicle.start.open);
	vehicle.end.close = row.Amount("end_close", vehicle.start.close);
	vehicle.end.service = row.Amount("end_service", vehicle.start.service);
	row.CheckWindow(vehicle.start, "start");
	row.CheckWindow(vehicle.end, "end");
	if (vehicle.end.close < vehicle.start.open) {
		row.Fail("end_close", "is before the start opens");
	}
	return vehicle;
}

} // namespace

VrpInput LoadPickDeliver(ClientContext &context, const std::string &orders_sql, const std::string &vehicles_sql,
                         const std::string &matrix_sql, double factor) {
	VrpInput input;
	input.problem.objective = VrpObjective::FewestVehiclesThenTime;
	input.problem.leave_at_open = true;
	NodeNumbers nodes(input.node_ids);

	auto order_columns = PairedOrderColumns();
	order_columns.push_back({"p_node_id", INTEGER_TYPE, true});
	order_columns.push_back({"d_node_id", INTEGER_TYPE, true});
	UniqueIds order_ids("orders");
	for (auto &cells : LoadVrpRows(context, orders_sql, "orders", order_columns)) {
		RowReader row("order", order_columns, cells);
		order_ids.Add(row.Id());
		auto order = ReadPairedOrder(row);
		order.pickup.node = nodes.Of(row.Integer("p_node_id"));
		order.delivery.node = nodes.Of(row.Integer("d_node_id"));
		input.problem.orders.push_back(std::move(order));
	}

	auto vehicle_columns = PairedVehicleColumns();
	vehicle_columns.push_back({"start_node_id", INTEGER_TYPE, true});
	vehicle_columns.push_back({"end_node_id", INTEGER_TYPE, false});
	UniqueIds vehicle_ids("vehicles");
	for (auto &cells : LoadVrpRows(context, vehicles_sql, "vehicles", vehicle_columns)) {
		RowReader row("vehicle", vehicle_columns, cells);
		vehicle_ids.Add(row.Id());
		auto vehicle = ReadPairedVehicle(row);
		vehicle.start.node = nodes.Of(row.Integer("start_node_id"));
		vehicle.end.node = row.Has("end_node_id") ? nodes.Of(row.Integer("end_node_id")) : vehicle.start.node;
		input.problem.vehicles.push_back(std::move(vehicle));
	}

	FillMatrix(input, nodes,
	           LoadLegs(context, "SELECT start_vid, end_vid, agg_cost FROM (" + matrix_sql + ")", factor));
	return input;
}

VrpInput LoadPickDeliverEuclidean(ClientContext &context, const std::string &orders_sql,
                                  const std::string &vehicles_sql, double factor) {
	VrpInput input;
	auto &problem = input.problem;
	problem.objective = VrpObjective::FewestVehiclesThenTime;
	problem.leave_at_open = true;

	std::vector<std::pair<double, double>> places;
	std::map<std::pair<double, double>, size_t> numbers;
	auto node_at = [&](double x, double y) {
		auto entry = numbers.emplace(std::make_pair(x, y), places.size());
		if (entry.second) {
			places.emplace_back(x, y);
			input.node_ids.push_back(static_cast<int64_t>(places.size()));
		}
		return entry.first->second;
	};

	auto order_columns = PairedOrderColumns();
	for (auto name : {"p_x", "p_y", "d_x", "d_y"}) {
		order_columns.push_back({name, NUMBER_TYPE, true});
	}
	UniqueIds order_ids("orders");
	for (auto &cells : LoadVrpRows(context, orders_sql, "orders", order_columns)) {
		RowReader row("order", order_columns, cells);
		order_ids.Add(row.Id());
		auto order = ReadPairedOrder(row);
		order.pickup.node = node_at(row.Number("p_x"), row.Number("p_y"));
		order.delivery.node = node_at(row.Number("d_x"), row.Number("d_y"));
		problem.orders.push_back(std::move(order));
	}

	auto vehicle_columns = PairedVehicleColumns();
	vehicle_columns.push_back({"start_x", NUMBER_TYPE, true});
	vehicle_columns.push_back({"start_y", NUMBER_TYPE, true});
	vehicle_columns.push_back({"end_x", NUMBER_TYPE, false});
	vehicle_columns.push_back({"end_y", NUMBER_TYPE, false});
	UniqueIds vehicle_ids("vehicles");
	for (auto &cells : LoadVrpRows(context, vehicles_sql, "vehicles", vehicle_columns)) {
		RowReader row("vehicle", vehicle_columns, cells);
		vehicle_ids.Add(row.Id());
		auto vehicle = ReadPairedVehicle(row);
		const double x = row.Number("start_x");
		const double y = row.Number("start_y");
		vehicle.start.node = node_at(x, y);
		vehicle.end.node = node_at(row.Number("end_x", x), row.Number("end_y", y));
		problem.vehicles.push_back(std::move(vehicle));
	}

	problem.node_count = places.size();
	for (auto &from : places) {
		for (auto &to : places) {
			const double distance = std::hypot(from.first - to.first, from.second - to.second);
			problem.cost.push_back(distance);
			problem.travel_time.push_back(distance * factor);
		}
	}
	return input;
}

VrpInput LoadOneDepot(ClientContext &context, const std::string &orders_sql, const std::string &vehicles_sql,
                      const std::string &matrix_sql, int64_t depot_id) {
	VrpInput input;
	auto &problem = input.problem;
	problem.objective = VrpObjective::FewestVehiclesThenTime;
	problem.leave_at_open = true;
	NodeNumbers nodes(input.node_ids);

	const std::vector<VrpColumn> order_columns = {{"id", INTEGER_TYPE, true},
	                                              {"order_unit", NUMBER_TYPE, true},
	                                              {"open_time", NUMBER_TYPE, true},
	                                              {"close_time", NUMBER_TYPE, true},
	                                              {"service_time", NUMBER_TYPE, true}};
	bool has_depot = false;
	VrpStop depot;
	UniqueIds order_ids("orders");
	for (auto &cells : LoadVrpRows(context, orders_sql, "orders", order_columns)) {
		RowReader row("order", order_columns, cells);
		order_ids.Add(row.Id());
		VrpStop stop;
		stop.node = nodes.Of(row.Id());
		stop.open = row.Amount("open_time");
		stop.close = row.Amount("close_time");
		stop.service = row.Amount("service_time");
		row.CheckWindow(stop, "location");
		if (row.Id() == depot_id) {
			if (row.Amount("order_unit") != 0) {
				throw InvalidInputException("duckrouting: the depot's 'order_unit' must be 0");
			}
			has_depot = true;
			depot = stop;
			continue;
		}
		VrpOrder order;
		order.id = row.Id();
		order.demand = row.Amount("order_unit");
		order.has_delivery = true;
		order.delivery = stop;
		problem.orders.push_back(std::move(order));
	}
	if (!has_depot) {
		throw InvalidInputException("duckrouting: depot %lld is not in the orders query",
		                            static_cast<long long>(depot_id));
	}

	const std::vector<VrpColumn> vehicle_columns = {{"vehicle_id", INTEGER_TYPE, true},
	                                                {"capacity", NUMBER_TYPE, true}};
	UniqueIds vehicle_ids("vehicles");
	for (auto &cells : LoadVrpRows(context, vehicles_sql, "vehicles", vehicle_columns)) {
		RowReader row("vehicle", vehicle_columns, cells);
		vehicle_ids.Add(row.Id());
		VrpVehicle vehicle;
		vehicle.id = row.Id();
		vehicle.capacity = row.Amount("capacity");
		vehicle.start = depot;
		vehicle.end = depot;
		vehicle.end.service = 0;
		problem.vehicles.push_back(std::move(vehicle));
	}

	std::vector<Leg> legs;
	for (auto &cell :
	     LoadCostMatrix(context, "SELECT src_id AS start_vid, dest_id AS end_vid, traveltime AS agg_cost FROM (" +
	                                 matrix_sql + ") AS __duckrouting_legs")) {
		legs.push_back(Leg {cell.start_vid, cell.end_vid, cell.agg_cost, cell.agg_cost});
	}
	FillMatrix(input, nodes, legs);
	return input;
}

VrpInput LoadDispatch(ClientContext &context, const std::string &orders_sql, const std::string &vehicles_sql,
                      const std::string &matrix_sql, double factor) {
	VrpInput input;
	auto &problem = input.problem;
	problem.objective = VrpObjective::Cost;
	NodeNumbers nodes(input.node_ids);

	// Vehicles come first because orders refer to them.
	const std::vector<VrpColumn> vehicle_columns = {{"id", INTEGER_TYPE, true},
	                                                {"start_node_id", INTEGER_TYPE, true},
	                                                {"end_node_id", INTEGER_TYPE, false},
	                                                {"capacity", NUMBER_TYPE, false},
	                                                {"start_open", NUMBER_TYPE, false},
	                                                {"end_close", NUMBER_TYPE, false},
	                                                {"max_duration", NUMBER_TYPE, false},
	                                                {"fixed_cost", NUMBER_TYPE, false},
	                                                {"break_open", NUMBER_TYPE, false},
	                                                {"break_close", NUMBER_TYPE, false},
	                                                {"break_duration", NUMBER_TYPE, false}};
	UniqueIds vehicle_ids("vehicles");
	std::unordered_map<int64_t, size_t> vehicle_numbers;
	for (auto &cells : LoadVrpRows(context, vehicles_sql, "vehicles", vehicle_columns)) {
		RowReader row("vehicle", vehicle_columns, cells);
		vehicle_ids.Add(row.Id());
		VrpVehicle vehicle;
		vehicle.id = row.Id();
		vehicle.capacity = row.Amount("capacity", kNoLimit);
		vehicle.max_duration = row.Amount("max_duration", kNoLimit);
		vehicle.fixed_cost = row.Amount("fixed_cost");
		vehicle.start.node = nodes.Of(row.Integer("start_node_id"));
		vehicle.start.open = row.Amount("start_open");
		vehicle.start.close = row.Amount("end_close", kNoLimit);
		vehicle.end.open = vehicle.start.open;
		vehicle.end.close = vehicle.start.close;
		row.CheckWindow(vehicle.start, "shift");
		vehicle.open_ended = !row.Has("end_node_id");
		if (!vehicle.open_ended) {
			vehicle.end.node = nodes.Of(row.Integer("end_node_id"));
		}
		const int given = row.Has("break_open") + row.Has("break_close") + row.Has("break_duration");
		if (given != 0 && given != 3) {
			throw InvalidInputException(
			    "duckrouting: vehicle %lld needs all of break_open, break_close and break_duration, or none",
			    static_cast<long long>(row.Id()));
		}
		if (given == 3) {
			vehicle.has_break = true;
			vehicle.rest.open = row.Amount("break_open");
			vehicle.rest.close = row.Amount("break_close");
			vehicle.rest.duration = row.Amount("break_duration");
			if (vehicle.rest.close < vehicle.rest.open) {
				row.Fail("break_close", "is before break_open");
			}
		}
		vehicle_numbers[vehicle.id] = problem.vehicles.size();
		problem.vehicles.push_back(std::move(vehicle));
	}

	const std::vector<VrpColumn> order_columns = {
	    {"id", INTEGER_TYPE, true},         {"demand", NUMBER_TYPE, false},
	    {"p_node_id", INTEGER_TYPE, false}, {"p_open", NUMBER_TYPE, false},
	    {"p_close", NUMBER_TYPE, false},    {"p_service", NUMBER_TYPE, false},
	    {"d_node_id", INTEGER_TYPE, false}, {"d_open", NUMBER_TYPE, false},
	    {"d_close", NUMBER_TYPE, false},    {"d_service", NUMBER_TYPE, false},
	    {"penalty", NUMBER_TYPE, false},    {"vehicle_ids", LogicalType::LIST(INTEGER_TYPE), false}};
	UniqueIds order_ids("orders");
	for (auto &cells : LoadVrpRows(context, orders_sql, "orders", order_columns)) {
		RowReader row("order", order_columns, cells);
		order_ids.Add(row.Id());
		const auto id = static_cast<long long>(row.Id());
		VrpOrder order;
		order.id = row.Id();
		order.demand = row.Amount("demand");
		order.has_pickup = row.Has("p_node_id");
		order.has_delivery = row.Has("d_node_id");
		if (!order.has_pickup && !order.has_delivery) {
			throw InvalidInputException("duckrouting: order %lld has neither a pickup nor a delivery", id);
		}
		if (order.has_pickup) {
			order.pickup.node = nodes.Of(row.Integer("p_node_id"));
			order.pickup.open = row.Amount("p_open");
			order.pickup.close = row.Amount("p_close", kNoLimit);
			order.pickup.service = row.Amount("p_service");
			row.CheckWindow(order.pickup, "pickup");
		}
		if (order.has_delivery) {
			order.delivery.node = nodes.Of(row.Integer("d_node_id"));
			order.delivery.open = row.Amount("d_open");
			order.delivery.close = row.Amount("d_close", kNoLimit);
			order.delivery.service = row.Amount("d_service");
			row.CheckWindow(order.delivery, "delivery");
		}
		order.optional = row.Has("penalty");
		order.penalty = row.Amount("penalty");
		if (row.Has("vehicle_ids")) {
			order.any_vehicle = false;
			for (auto &value : duckdb::ListValue::GetChildren(row.Raw("vehicle_ids"))) {
				if (value.IsNull()) {
					row.Fail("vehicle_ids", "must not contain NULL");
				}
				const auto entry = vehicle_numbers.find(value.GetValue<int64_t>());
				if (entry == vehicle_numbers.end()) {
					throw InvalidInputException(
					    "duckrouting: order %lld: vehicle %lld in 'vehicle_ids' is not in the vehicles query", id,
					    static_cast<long long>(value.GetValue<int64_t>()));
				}
				order.vehicles.push_back(entry->second);
			}
			if (order.vehicles.empty()) {
				row.Fail("vehicle_ids", "must not be empty");
			}
		}
		problem.orders.push_back(std::move(order));
	}

	FillMatrix(input, nodes, LoadLegs(context, matrix_sql, factor));
	return input;
}

} // namespace duckrouting
