#!/usr/bin/env python3
"""Check the simulator's concurrency and request lifecycle through its JSON CLI.

Usage: python3 tests/smoke_test.py /path/to/toy_client_server_simulator

The executable inherits the caller's environment, including any library paths.
Only Python's standard library is required.
"""

import argparse
import json
import math
from pathlib import Path
import subprocess
import sys
import unittest


def configuration(*, clients=2, workers=2, cores=1, requests=1,
                  upload=0, compute=0, write=0, multipliers=None):
    return {
        "design": {
            "num_clients": clients,
            "num_server_cores": cores,
            "num_server_workers": workers,
            "num_requests_per_client": requests,
            "base_request": {
                "upload_bytes": upload,
                "compute_flops": compute,
                "write_bytes": write,
            },
            "request_size_multipliers": [1.0] if multipliers is None else multipliers,
        },
        "parameters": {
            "network_bandwidth_bytes_per_second": 1,
            "server_cpu_speed_flops_per_second": 1,
            "server_disk_write_bandwidth_bytes_per_second": 1,
        },
    }


class SimulatorSmokeTests(unittest.TestCase):
    executable = None
    tolerance = 1e-7

    def invoke(self, config_or_path):
        argument = (str(config_or_path) if isinstance(config_or_path, Path)
                    else json.dumps(config_or_path))
        return subprocess.run(
            [str(self.executable), argument],
            capture_output=True, text=True, timeout=15,
        )

    def simulate(self, config_or_path):
        process = self.invoke(config_or_path)
        self.assertEqual(
            process.returncode, 0,
            f"Simulator failed:\n{process.stderr}\n{process.stdout}",
        )
        try:
            return json.loads(process.stdout)
        except json.JSONDecodeError as error:
            self.fail(f"Invalid JSON output: {error}\n{process.stdout}\n{process.stderr}")

    def assert_close(self, actual, expected):
        self.assertTrue(
            math.isclose(actual, expected, rel_tol=1e-8, abs_tol=self.tolerance),
            f"Expected {expected}, got {actual}",
        )

    def check_trace(self, result, config):
        design = config["design"]
        clients = design["num_clients"]
        requests_per_client = design["num_requests_per_client"]
        workers = design["num_server_workers"]
        total = clients * requests_per_client
        events = result["requests"]
        self.assertEqual(result["num_completed_requests"], total)
        self.assertEqual(len(events), total)
        self.assertEqual([event["request_id"] for event in events], list(range(total)))

        stages = (
            "submitted_at_seconds", "upload_completed_at_seconds",
            "processing_started_at_seconds", "compute_completed_at_seconds",
            "completed_at_seconds",
        )
        per_client = [[] for _ in range(clients)]
        per_worker = [[] for _ in range(workers)]
        occupancy_changes = []
        pattern = design["request_size_multipliers"]
        base = design["base_request"]

        for event in events:
            client = event["client_id"]
            index = event["client_request_index"]
            worker = event["worker_id"]
            self.assertIn(client, range(clients))
            self.assertIn(index, range(requests_per_client))
            self.assertIn(worker, range(workers))
            self.assertEqual(event["request_id"], client * requests_per_client + index)
            multiplier = pattern[index % len(pattern)]
            self.assert_close(event["size_multiplier"], multiplier)
            # The fixtures use integral byte products, avoiding rounding ambiguity.
            for key in ("upload_bytes", "compute_flops", "write_bytes"):
                self.assert_close(event[key], base[key] * multiplier)

            times = [event[stage] for stage in stages]
            self.assertTrue(all(math.isfinite(value) and value >= 0 for value in times))
            for earlier, later in zip(times, times[1:]):
                self.assertLessEqual(earlier, later + self.tolerance)
            per_client[client].append(event)

            start, end = event["processing_started_at_seconds"], event["completed_at_seconds"]
            per_worker[worker].append((start, end))
            if end > start:
                occupancy_changes.extend(((start, 1), (end, -1)))

        # A client starts its next upload only after the complete CPU/write response.
        for client_events in per_client:
            client_events.sort(key=lambda event: event["client_request_index"])
            self.assertEqual(
                [event["client_request_index"] for event in client_events],
                list(range(requests_per_client)),
            )
            for previous, following in zip(client_events, client_events[1:]):
                self.assert_close(following["submitted_at_seconds"],
                                  previous["completed_at_seconds"])

        # Each worker remains occupied until its request's storage write completes.
        for intervals in per_worker:
            intervals.sort()
            for previous, following in zip(intervals, intervals[1:]):
                self.assertLessEqual(previous[1], following[0] + self.tolerance)
        active = 0
        for _, change in sorted(occupancy_changes):  # Releases precede starts at a tie.
            active += change
            self.assertGreaterEqual(active, 0)
            self.assertLessEqual(active, workers)
        self.assertEqual(active, 0)
        self.assert_close(result["makespan_seconds"],
                          max((event["completed_at_seconds"] for event in events), default=0))

    def test_sample_trace_and_worker_limits(self):
        sample = Path(__file__).resolve().parents[1] / "sample_input.json"
        config = json.loads(sample.read_text())
        result = self.simulate(sample)
        self.check_trace(result, config)

    def test_zero_requests_shuts_down(self):
        config = configuration(clients=3, workers=4, requests=0)
        result = self.simulate(config)
        self.check_trace(result, config)
        self.assertEqual(result["requests"], [])
        self.assert_close(result["makespan_seconds"], 0)

    def test_network_uploads_overlap_with_one_worker(self):
        single = self.simulate(configuration(clients=1, workers=1, upload=10))
        config = configuration(clients=2, workers=1, upload=10)
        concurrent = self.simulate(config)
        self.check_trace(concurrent, config)
        # Measure the one-flow reference: SimGrid's default network model applies
        # bandwidth corrections, so raw size / nominal bandwidth is not the oracle.
        reference = single["makespan_seconds"]
        self.assertGreater(reference, 0)
        for event in concurrent["requests"]:
            self.assert_close(event["upload_completed_at_seconds"], 2 * reference)
            self.assert_close(event["completed_at_seconds"], 2 * reference)

    def test_cpu_capacity_and_worker_limit(self):
        for cores, workers, expected in ((1, 2, [20, 20]),
                                         (2, 2, [10, 10]),
                                         (4, 1, [10, 20])):
            with self.subTest(cores=cores, workers=workers):
                config = configuration(cores=cores, workers=workers, compute=10)
                result = self.simulate(config)
                self.check_trace(result, config)
                times = sorted(event["completed_at_seconds"] for event in result["requests"])
                for actual, wanted in zip(times, expected):
                    self.assert_close(actual, wanted)

    def test_disk_writes_share_bandwidth(self):
        config = configuration(write=10)
        result = self.simulate(config)
        self.check_trace(result, config)
        for event in result["requests"]:
            self.assert_close(event["completed_at_seconds"], 20)

    def test_short_upload_can_overtake_an_earlier_large_upload(self):
        # Closed-loop clients become staggered by the worker queue. Later small
        # uploads can then finish while earlier large uploads remain in flight.
        config = configuration(clients=8, workers=1, requests=3,
                               upload=10, compute=10, multipliers=[1.0, 4.0])
        result = self.simulate(config)
        self.check_trace(result, config)
        events = result["requests"]
        overtakes = [
            (large, small)
            for large in events for small in events
            if large["upload_bytes"] > small["upload_bytes"] > 0
            and large["submitted_at_seconds"] < small["submitted_at_seconds"]
            and small["submitted_at_seconds"] < small["upload_completed_at_seconds"]
            and small["processing_started_at_seconds"] < large["upload_completed_at_seconds"]
        ]
        self.assertTrue(overtakes, "A later short upload should be processed before an older large upload finishes")
        # With one worker, the ready queue must preserve upload-completion order.
        processing_order = sorted(events, key=lambda event: event["processing_started_at_seconds"])
        ready_times = [event["upload_completed_at_seconds"] for event in processing_order]
        self.assertEqual(ready_times, sorted(ready_times))

    def test_zero_workers_is_rejected(self):
        process = self.invoke(configuration(workers=0))
        self.assertNotEqual(process.returncode, 0)
        self.assertIn("worker", process.stderr.lower())
        self.assertIn("positive", process.stderr.lower())

    def test_empty_multiplier_pattern_is_rejected(self):
        process = self.invoke(configuration(multipliers=[]))
        self.assertNotEqual(process.returncode, 0)
        self.assertIn("request_size_multipliers", process.stderr)
        self.assertIn("empty", process.stderr.lower())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    args = parser.parse_args()
    executable = args.executable.expanduser().resolve()
    if not executable.is_file():
        parser.error(f"Executable does not exist: {executable}")
    SimulatorSmokeTests.executable = executable
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(SimulatorSmokeTests)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
