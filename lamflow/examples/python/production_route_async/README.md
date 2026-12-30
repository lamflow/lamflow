# Production route + async events

This example combines the production-facing pieces of LamFlow:

- ordinary Python kernels and an engine-provided `type: route` node;
- packet metadata for confidence/category routing;
- `async for` typed output events;
- bounded queues and graceful cancellation;
- periodic diagnostic DOT/SVG snapshots.

Run from the repository root after building the Python extension:

```sh
PYTHONPATH=.pydeps:lamflow/python python3 \
  lamflow/examples/python/production_route_async/production_route_async.py
```

Install Graphviz separately if SVG snapshots are desired.
