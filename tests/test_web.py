"""Smoke tests for the FastAPI backend. Run from the repo root after `make all`:
    python -m pytest tests/test_web.py   (or: python tests/test_web.py)
"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from fastapi.testclient import TestClient  # noqa: E402

from web.backend.app import app  # noqa: E402

client = TestClient(app)
PAPER = "1,0,2,8\n2,0,1,4\n3,0,3,6\n"


class WebTests(unittest.TestCase):
    def test_lists(self):
        self.assertEqual(len(client.get("/api/policies").json()), 7)
        names = [w["name"] for w in client.get("/api/workloads").json()]
        self.assertIn("W1", names)

    def test_aadrr_paper_example(self):
        r = client.post("/api/simulate", json={"csv": PAPER, "policy": "aadrr", "switch_cost": 0})
        self.assertEqual(r.status_code, 200)
        runs = [s["pid"] for s in r.json()["gantt"] if s["kind"] == "RUN"]
        self.assertEqual(runs, ["2", "3", "1"])

    def test_compare_all(self):
        r = client.post("/api/compare", json={"workload": "W1"})
        self.assertEqual(r.status_code, 200)
        self.assertEqual(len(r.json()), 7)

    def test_errors(self):
        self.assertEqual(client.post("/api/simulate", json={"csv": "bad", "policy": "fcfs"}).status_code, 400)
        self.assertEqual(client.post("/api/simulate", json={"workload": "../x", "policy": "fcfs"}).status_code, 404)
        self.assertEqual(client.post("/api/simulate", json={"workload": "W1", "policy": "nope"}).status_code, 400)


if __name__ == "__main__":
    unittest.main(verbosity=2)
