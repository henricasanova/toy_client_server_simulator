# toy_client_server_simulator

A toy client-server simulator written with SimGrid. Each request uploads input,
performs computation on the server, writes output to its disk, and returns a
completion acknowledgment.

## Build and run

The project requires CMake 3.30 or later, a C++23 compiler, Boost.JSON, and SimGrid.
The implementation has been built and run with SimGrid 4.1 and Boost 1.83.

```sh
cmake -S . -B build
cmake --build build -j
./build/toy_client_server_simulator sample_input.json
```

The executable accepts either a JSON file path or a JSON object as its single
argument. It writes one JSON result to stdout. Input errors are reported to stderr
with a nonzero exit status. For dependencies installed outside the usual search
paths, the existing CMake project accepts `CMAKE_PREFIX_PATH`, `SIMGRID_LIBRARY`,
and `SimGrid_INCLUDE_DIR`.

## Input semantics

See `sample_input.json` or run the executable with `--help` for the input schema.

- `design.num_requests_per_client` is the number of requests **per client**. Total request
  count is `num_clients * num_requests_per_client`.
- `num_server_cores` is physical CPU capacity. The parameter
  `server_cpu_speed_flops_per_second` is the speed of each core.
- `num_server_workers` is application concurrency. Each worker executes one
  single-threaded computation, then waits for that request's disk write. Multiple
  workers can share a core or use different cores; writes can also overlap.
- Each client has at most one outstanding request. It submits its next request
  only after receiving acknowledgment of the previous request's completed write.
- For request index `i`, each client uses
  `request_size_multipliers[i % request_size_multipliers.size()]`. The same
  multiplier scales upload bytes, compute FLOPs, and written bytes. Clients use
  the same starting phase; the provided sample uses `[1, 4, 1]` for every client.
- Byte products are rounded to the nearest integer byte (halfway values round
  upward). Computation amounts retain their floating-point values.
- Client, worker, and core counts and the three resource rates must be positive.
  Request count may be zero. Request demands and multipliers may be zero, and
  the multiplier array must be nonempty. Numeric demands must be finite.

The current platform has a single shared network link, zero link latency, and one
server disk. The simulator uses SimGrid's configured resource models, including
its network correction factors; it does not substitute `bytes / bandwidth`
formulas for simulated activities.

## Client and server implementation

The server has one dispatcher and exactly `num_server_workers` worker actors.
The dispatcher keeps up to `num_clients` asynchronous mailbox receives posted,
enough for all clients' possible concurrent uploads. It uses
`ActivitySet::wait_any()` to enqueue each upload as it completes. Thus receiving
an earlier large request does not delay delivery of a later short request that
has already finished uploading.

Completed uploads enter a FIFO ready queue protected by a SimGrid mutex and
condition variable. Worker availability does not control whether an upload can
progress. The dispatcher/queue have no modeled CPU or memory-capacity overhead.
The queue lock is released before computation, disk I/O, and acknowledgments, so
those operations contend through SimGrid's resource models.

A worker records completion immediately after the disk write, then sends a
zero-byte acknowledgment to the requesting client's private mailbox. Under the
current zero-latency platform, the acknowledgment adds no simulated duration.
If latency is later introduced, this synchronous acknowledgment will occupy the
worker until the reply transfer completes; that behavior should be revisited
if workers are intended to release requests before reply delivery.

Mailbox payload ownership moves from the client to the dispatcher, ready queue,
and worker, and returns to the client with the acknowledgment. Requests are held
by `std::unique_ptr` between communications.

After all expected uploads are received, the dispatcher closes the ready queue.
Workers finish queued requests and exit; the server joins them. No actors need
to be daemonized, and a zero-request execution terminates with an empty trace.

## Output

The returned object contains:

- `makespan_seconds`: elapsed simulated time for the complete execution.
- `num_completed_requests`: total number of completed requests.
- `requests`: one record per request, ordered by client ID and then that client's
  request index, independent of completion order.

The stable global ID is
`request_id = client_id * num_requests_per_client + client_request_index` (all indices start
at zero). Each record contains those IDs, the worker ID, multiplier, actual
demands, and five timestamps:

| Field | Event |
| --- | --- |
| `submitted_at_seconds` | Client starts sending the request. |
| `upload_completed_at_seconds` | Dispatcher collects the finished upload. |
| `processing_started_at_seconds` | A worker takes the request from the ready queue. |
| `compute_completed_at_seconds` | The request's computation completes. |
| `completed_at_seconds` | The request's disk write completes. |

For a calibration observation consisting only of request-completion times, use
`completed_at_seconds` in array order. The additional timestamps are diagnostics
for inspecting overlap, queueing, and resource contention. No synthetic
measurement noise is added by the simulator.

## Behavioral checks

The integration checks use Python's standard library and the built executable:

```sh
python3 tests/smoke_test.py ./build/toy_client_server_simulator
```

They exercise request accounting, closed-loop clients, overlapping uploads,
separate worker/core limits, shared disk throughput, and clean shutdown.
