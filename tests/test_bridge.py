"""Host tests for how the bridge names its source (no network: the target thread is not started).

Run: python -m unittest tests/test_bridge.py
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "host"))
import bridge  # noqa: E402


class FakeHub:
    def __init__(self):
        self.sent, self.status = [], []

    def publish(self, kind, obj):
        self.sent.append((kind, obj))

    def on_status(self, st):
        self.status.append(st)


def target(hub):
    t = bridge.TargetSource.__new__(bridge.TargetSource)   # skip __init__: it opens a socket thread
    t.hub, t.addr, t.replies = hub, ("10.0.0.5", 7070), None
    t.label = "QNX target 10.0.0.5:7070"
    return t


class SourceLabel(unittest.TestCase):
    def test_label_comes_from_the_device(self):
        hub = FakeHub(); t = target(hub)
        t._line(b'{"t":1,"os":"QNX 8.0.0 x86_64"}')
        self.assertEqual(t.label, "QNX 8.0.0 x86_64 target 10.0.0.5:7070")
        self.assertIn(("source", {"source": t.label}), hub.sent)

    def test_label_sent_once(self):
        hub = FakeHub(); t = target(hub)
        for _ in range(3):
            t._line(b'{"t":1,"os":"QNX 8.0.0 x86_64"}')
        self.assertEqual(sum(1 for k, _ in hub.sent if k == "source"), 1)

    def test_old_target_without_os_keeps_label(self):
        hub = FakeHub(); t = target(hub)
        t._line(b'{"t":1}')
        self.assertEqual(t.label, "QNX target 10.0.0.5:7070")
        self.assertEqual(hub.sent, [])


class SupervisorDown(unittest.TestCase):
    """Killing the supervisor must never be logged as the therapist resuming the exercise."""

    def texts(self, hub):
        return [e["text"] for e in hub.events]

    def test_down_and_back_is_not_a_resume(self):
        hub = bridge.Hub()
        hub.on_status({"t": 1, "estop": 1, "estop_reason": "spasm", "plan": {"gen": 1}})
        hub.on_status({"supervisor": "down"})
        hub.on_status({"t": 2, "estop": 1, "estop_reason": "boot", "plan": {"gen": 1}})
        texts = self.texts(hub)
        self.assertNotIn("Therapist resumed the exercise", texts)
        self.assertNotIn("New exercise plan active", texts)
        self.assertTrue(any("supervisor stopped" in t for t in texts), texts)
        self.assertTrue(any("supervisor is back" in t for t in texts), texts)

    def test_real_resume_still_logged(self):
        hub = bridge.Hub()
        hub.on_status({"t": 1, "estop": 1, "estop_reason": "spasm", "plan": {"gen": 1}})
        hub.on_status({"t": 2, "estop": 0, "estop_reason": "none", "plan": {"gen": 1}})
        self.assertIn("Therapist resumed the exercise", self.texts(hub))


if __name__ == "__main__":
    unittest.main()
