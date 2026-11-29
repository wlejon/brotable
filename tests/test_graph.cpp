#include "brotable/table_graph.h"

#include <array>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>
#include <unordered_map>

using namespace brotable;

int main() {
    // Heap / VM object graph:
    // root(0) -> 1, 2
    // 1 -> 3, 2 -> 3
    // 3 -> 4 -> 5
    // 5 -> 3 (cycle!)
    // garbage island: 90 -> 91
    Table nodes({{"id", ColType::I64}, {"bytes", ColType::F64}});
    auto addNode = [&](int64_t id, double bytes) {
        std::array<ScalarValue, 2> row{ScalarValue::makeI64(id), ScalarValue::makeF64(bytes)};
        nodes.appendRow(row);
    };
    addNode(0, 10.0);
    addNode(1, 20.0);
    addNode(2, 30.0);
    addNode(3, 40.0);
    addNode(4, 50.0);
    addNode(5, 60.0);
    addNode(90, 500.0);
    addNode(91, 600.0);

    Table edges({{"src", ColType::I64}, {"dst", ColType::I64}, {"w", ColType::F64}});
    auto addEdge = [&](int64_t s, int64_t d, double w) {
        std::array<ScalarValue, 3> row{ScalarValue::makeI64(s), ScalarValue::makeI64(d), ScalarValue::makeF64(w)};
        edges.appendRow(row);
    };
    addEdge(0, 1, 1.0);
    addEdge(0, 2, 5.0);
    addEdge(1, 3, 1.0);
    addEdge(2, 3, 1.0);
    addEdge(3, 4, 2.0);
    addEdge(4, 5, 2.0);
    addEdge(5, 3, 1.0);
    addEdge(90, 91, 1.0);

    auto eSnap = edges.snapshot();
    auto nSnap = nodes.snapshot();

    GraphOptions opts;
    opts.srcCol = "src";
    opts.dstCol = "dst";
    opts.weightCol = "w";
    std::string err;
    auto g = GraphIndex::build(*eSnap, opts, &err);
    assert(g && err.empty());
    assert(g->nodeCount() == 8);
    assert(g->edgeCount() == 8);
    assert(g->degreeOut(0) == 2);
    assert(g->degreeIn(3) == 3);

    // BFS from root 0
    int64_t roots[] = {0};
    auto bfsRes = g->bfs(roots);
    assert(bfsRes.nodes.size() == 6);  // 0..5, not 90..91
    auto bfsTbl = bfsRes.toTable();
    assert(bfsTbl && bfsTbl->rowCount() == 6);

    // Weighted shortest path 0 -> 3 (via 1 is 1+1=2 vs via 2 is 5+1=6)
    auto sp = g->shortestPath(0, 3, true);
    assert(sp.found);
    assert(sp.nodes.size() == 3);
    assert(sp.nodes[0] == 0 && sp.nodes[1] == 1 && sp.nodes[2] == 3);
    assert(std::abs(sp.totalWeight - 2.0) < 1e-6);

    // Connected components: 2 WCCs ({0..5}, {90,91}), and SCC {3,4,5}
    auto wcc = g->connectedComponents(true);
    assert(wcc.componentCount == 2);
    auto scc = g->connectedComponents(false);
    assert(scc.componentCount == 6);  // {0},{1},{2},{3,4,5},{90},{91}
    auto compTbl = scc.toTable();
    assert(compTbl && compTbl->rowCount() == 8);

    // Topological sort detects cycle
    auto topo = g->topologicalSort();
    assert(topo.hasCycle);

    // Dominator tree from root 0
    auto dom = g->dominators(0, nSnap.get(), "id", "bytes");
    assert(dom.nodes.size() == 6);
    std::unordered_map<int64_t, size_t> pos;
    for (size_t i = 0; i < dom.nodes.size(); ++i) pos[dom.nodes[i]] = i;

    // 3 is reached from both 1 and 2 -> idom(3) == 0; 4 is dominated by 3; 5 by 4
    assert(dom.idom[pos[0]] == 0);
    assert(dom.idom[pos[1]] == 0);
    assert(dom.idom[pos[2]] == 0);
    assert(dom.idom[pos[3]] == 0);
    assert(dom.idom[pos[4]] == 3);
    assert(dom.idom[pos[5]] == 4);

    // Retained weights:
    // 5 retains 60; 4 retains 50+60=110; 3 retains 40+110=150;
    // 1 retains 20; 2 retains 30; 0 retains 10+20+30+150=210!
    assert(std::abs(dom.retainedWeight[pos[5]] - 60.0) < 1e-6);
    assert(std::abs(dom.retainedWeight[pos[4]] - 110.0) < 1e-6);
    assert(std::abs(dom.retainedWeight[pos[3]] - 150.0) < 1e-6);
    assert(std::abs(dom.retainedWeight[pos[0]] - 210.0) < 1e-6);

    auto domTbl = dom.toTable();
    assert(domTbl && domTbl->rowCount() == 6);

    // Subgraph induced on {0, 1, 3} -> edges (0->1) and (1->3)
    int64_t sub[] = {0, 1, 3};
    auto subLocs = g->subgraphEdges(sub, true);
    assert(subLocs.size() == 2);

    std::cout << "test_graph passed\n";
    return 0;
}
