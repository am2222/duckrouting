# Changelog

## [0.1.8](https://github.com/am2222/duckrouting/compare/v0.1.7...v0.1.8) (2026-12-27)


### Features

* **docs:** add interactive vehicle routing demo ([1a6090f](https://github.com/am2222/duckrouting/commit/1a6090f656949677447e370e775e0d1ab19bfe8d))

## [0.1.7](https://github.com/am2222/duckrouting/compare/v0.1.6...v0.1.7) (2026-12-27)


### Features

* **vrp:** add vehicle routing with capacities, time windows, and breaks ([b4b253e](https://github.com/am2222/duckrouting/commit/b4b253ef1a9a02a0c264f746968b9e1465e854c5))

## [0.1.6](https://github.com/am2222/duckrouting/compare/v0.1.5...v0.1.6) (2026-10-21)


### Features

* build against DuckDB v2.0.0 ([6df1dcc](https://github.com/am2222/duckrouting/commit/6df1dcc50f298f4327e0fdc70e9e08834739d0af))

## [0.1.5](https://github.com/am2222/duckrouting/compare/v0.1.4...v0.1.5) (2026-09-30)


### Features

* **demo:** enhance service area description and alpha shape computation ([1b95365](https://github.com/am2222/duckrouting/commit/1b953655a461e4bf099a7edd407b921690d7072f))
* **routing-modes:** add area feature to routing modes and alpha shape logic ([1b95365](https://github.com/am2222/duckrouting/commit/1b953655a461e4bf099a7edd407b921690d7072f))


### Bug Fixes

* **workflows:** update DuckDB version to v1.5.6 in CI workflows ([1b95365](https://github.com/am2222/duckrouting/commit/1b953655a461e4bf099a7edd407b921690d7072f))

## [0.1.4](https://github.com/am2222/duckrouting/compare/v0.1.3...v0.1.4) (2026-09-30)


### Features

* **map-matching:** implement map matching algorithm and update demo ([6563fb8](https://github.com/am2222/duckrouting/commit/6563fb803e5f3f405e0fe11dd75b096696293434))

## [0.1.3](https://github.com/am2222/duckrouting/compare/v0.1.2...v0.1.3) (2026-09-23)


### Features

* **docs:** add function documentation for duckrouting functions ([28b5b42](https://github.com/am2222/duckrouting/commit/28b5b427b9d871a8b7f51992cc6ce12f796152c5))
* **docs:** enhance function documentation and argument naming in tests ([5617efc](https://github.com/am2222/duckrouting/commit/5617efc9e07ce3f38ca272c986b28a00a8ac3012))
* **scripts:** add script to build demo road network from OSM data ([004479c](https://github.com/am2222/duckrouting/commit/004479c61ceec7e9c50d9793844c3b758f9e9cd7))


### Bug Fixes

* **tests:** update assertion for duckdb_functions() argument names ([8d82f32](https://github.com/am2222/duckrouting/commit/8d82f32b35d624733e2a6bba1c9cb0ad001f4ba7))

## [0.1.2](https://github.com/am2222/duckrouting/compare/v0.1.1...v0.1.2) (2026-09-22)


### Features

* **svg:** add social SVG for duckrouting project ([4d69a7e](https://github.com/am2222/duckrouting/commit/4d69a7e23396a2382a8f368e2d0814b0bdb948b4))

## [0.1.1](https://github.com/am2222/duckrouting/compare/v0.1.0...v0.1.1) (2026-09-19)


### Features

* **astar:** implement A* algorithm with heuristic options and tests ([5a8a001](https://github.com/am2222/duckrouting/commit/5a8a001e1d237983142c4a85bf985047c6658228))
* **contraction:** implement contraction operators and geometry helpers ([74b5027](https://github.com/am2222/duckrouting/commit/74b5027c9ec176dcbbd4b5c78264c8b68b44dff5))
* **dijkstra:** enhance DijkstraVia with strict and u_turn_on_edge options ([5144a2d](https://github.com/am2222/duckrouting/commit/5144a2dba77ef96eae962c21ff11343f4e1220f1))
* **dijkstra:** implement Dijkstra's algorithm for shortest paths ([21a7e33](https://github.com/am2222/duckrouting/commit/21a7e332cacfdcc213fe5666a60b43c08b12177a))
* **docs:** add A* algorithm documentation and update function catalog ([d7dd81f](https://github.com/am2222/duckrouting/commit/d7dd81f8994c1a2a61c83838b4f6b8896adac93d))
* **docs:** add documentation for spanning trees and update config ([3734482](https://github.com/am2222/duckrouting/commit/3734482f238a29f274d74cc1df6e3a8b4989921a))
* **duckrouting:** implement bidirectional search algorithms and utilities ([e89cd74](https://github.com/am2222/duckrouting/commit/e89cd746a72391e99f1eaf3daefbe7ca7dc2de7a))
* **flow:** implement max flow algorithms and related functions ([4492691](https://github.com/am2222/duckrouting/commit/4492691dc94fde0ff487c37a37ac16088d3f67cf))
* **graph:** add connected components and related functions ([775885a](https://github.com/am2222/duckrouting/commit/775885aaa64e7c08459ba7ae2efc2bb6b2084279))
* **graph:** add new graph algorithms for coloring, planarity, and metrics ([676a2a2](https://github.com/am2222/duckrouting/commit/676a2a28dad4817073572ba4d6c750a93b4b0720))
* implement TRSP algorithm with turn restrictions and history tracking ([29a6377](https://github.com/am2222/duckrouting/commit/29a6377edc8824d9f87ebc84f6f73bf976046471))
* initialize DuckDB extension with build and test configurations ([e575641](https://github.com/am2222/duckrouting/commit/e5756414f947863dd534fecf31b31ef647735f65))
* **routing:** add Dijkstra via, near, near cost, and KSP functions ([2f9e688](https://github.com/am2222/duckrouting/commit/2f9e688e4543bcca6730ad2e71f4683c111ee083))
* **routing:** implement contraction hierarchies and with points functionality ([73a0325](https://github.com/am2222/duckrouting/commit/73a0325d3e31f9a470698531aabe0641d469f500))
* **spanning:** add Kruskal and Prim algorithms with traversals ([3734482](https://github.com/am2222/duckrouting/commit/3734482f238a29f274d74cc1df6e3a8b4989921a))
* **tests:** add tests for spanning trees and their traversals ([3734482](https://github.com/am2222/duckrouting/commit/3734482f238a29f274d74cc1df6e3a8b4989921a))
* **transform:** add line graph and Chinese postman algorithms ([82b824e](https://github.com/am2222/duckrouting/commit/82b824e2462044700f89ab07accd94399444af66))
* **traversal:** add graph traversal functions including BFS, DFS, and pathfinding ([45f28b7](https://github.com/am2222/duckrouting/commit/45f28b77c5d7d0cfbda390935792517e3f00e09f))
* **trsp:** add turn-restricted shortest path functions and tests ([6622dbc](https://github.com/am2222/duckrouting/commit/6622dbc00008c28e4b4f738c7461997ad53ed5c3))
* **tsp:** implement Travelling Salesman Problem algorithms and tests ([36041d1](https://github.com/am2222/duckrouting/commit/36041d1f60cfe0d6a853fd0f2d6d8c0bcf88aa4f))
* **with_points:** add withPoints family functions and tests ([f58ed39](https://github.com/am2222/duckrouting/commit/f58ed39e053c0bafafc14a0a5be5f7740b8db465))
