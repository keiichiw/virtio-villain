# Test results

| Verdict | Meaning |
| --- | --- |
| `PASS` | The test met its expectations. |
| `FAIL` | The test did not meet its expectations. |
| `SKIP` | A required device, feature or other precondition was unavailable. |
| `INFRA` | An infrastructure problem prevented a reliable result. |
| `XFAIL` | A test marked as an expected failure failed. |
| `XPASS` | A test marked as an expected failure passed unexpectedly. This fails the run. |

Virtio also reports `REJECT` and `WEDGED`. See [Virtio test results](virtio/README.md#test-results) for these verdicts and how retries affect results.
