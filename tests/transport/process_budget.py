"""Process watchdogs only. Keep the protocol and simulated network delays intact."""
import os


def process_timeout(seconds):
    return None if os.environ.get("MB2_NO_TEST_TIMEOUTS") == "ON" else seconds * 3
