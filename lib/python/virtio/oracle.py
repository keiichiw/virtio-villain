# SPDX-License-Identifier: Apache-2.0
"""Supervised Python runner for the userspace Virtio oracle harness."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

from rig import cli, console, process, reporting
from rig import results as outcome
from rig import session
from rig.diagnostics import security_triage
from virtio import TAG, output_directory
from virtio.runner import get_test_list

_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_RUNNER = str(output_directory(_ROOT) / "oracle")


def build_command(runner, oracle_path, test_id, *, singleport=False, no_emerg=False):
    """Build the C oracle runner command line for one test."""
    cmd = [str(runner), "--oracle", str(oracle_path)]
    if singleport:
        cmd.append("--singleport")
    if no_emerg:
        cmd.append("--no-emerg")
    cmd.append(test_id)
    return cmd


def run_test(runner, oracle_path, test_id, timeout, *,
             singleport=False, no_emerg=False, stop=None, env=None):
    """Execute one test under rig.process supervision and return (id, status, output).

    Verdicts are parsed strictly from stdout. Because process.capture starts
    a new session, a timeout or interrupt kills both the C runner and its
    child oracle process group together. A private TMPDIR ensures synthetic
    sysfs directories are always cleaned up even on SIGKILL.
    """
    cmd = build_command(
        runner, oracle_path, test_id, singleport=singleport, no_emerg=no_emerg)
    with tempfile.TemporaryDirectory(prefix=f"vv-oracle-{test_id}.") as tmpdir:
        child_env = dict(os.environ if env is None else env)
        child_env["TMPDIR"] = tmpdir
        try:
            completed = process.capture(
                cmd, timeout=timeout, start_new_session=True,
                stop=stop, env=child_env)
            stdout = completed.stdout.decode(errors="replace")
            stderr = completed.stderr
            status = outcome.parse_verdict(stdout, completed.returncode, TAG, ())
            if completed.returncode != 0 and status not in outcome.FAILURES:
                status = "FAIL"
            output = console.merge_streams(stdout, [stderr] if stderr else [])
            return [(test_id, status, output)]
        except subprocess.TimeoutExpired as error:
            raw_out = error.output or b""
            raw_err = error.stderr or b""
            stdout = (raw_out.decode(errors="replace")
                      if isinstance(raw_out, bytes) else raw_out)
            stderr_chunks = [
                raw_err if isinstance(raw_err, bytes) else raw_err.encode()
            ]
            parse_text = stdout + outcome.timeout_note(TAG, timeout)
            status = outcome.parse_verdict(parse_text, 0, TAG, ())
            if status not in outcome.FAILURES:
                status = "WEDGED"
            output = console.merge_streams(
                parse_text, stderr_chunks if raw_err else [])
            return [(test_id, status, output)]
        except OSError as error:
            return [(test_id, "FAIL", str(error))]


def build_parser():
    parser = argparse.ArgumentParser(
        description="Run Virtio tests against an external DEV_* oracle process.",
        formatter_class=cli.ShortFirstHelpFormatter,
        add_help=False,
    )

    g_target = parser.add_argument_group("oracle and runner")
    g_target.add_argument(
        "--oracle", default=None, metavar="PATH",
        help="Path to DEV_* oracle binary (default: $LEAN_VIRTIO_ORACLE)")
    g_target.add_argument(
        "--runner", default=DEFAULT_RUNNER, metavar="PATH",
        help=f"Path to C oracle runner binary (default: {DEFAULT_RUNNER})")
    g_target.add_argument(
        "--singleport", action="store_true",
        help="Configure console oracle without VIRTIO_CONSOLE_F_MULTIPORT")
    g_target.add_argument(
        "--no-emerg", action="store_true",
        help="Configure console oracle without VIRTIO_CONSOLE_F_EMERG_WRITE")

    g_sel = parser.add_argument_group("test selection")
    g_sel.add_argument(
        "tests", nargs="*", metavar="TEST",
        help="Run only these test IDs (default: all compiled tests)")
    g_sel.add_argument(
        "--list", action="store_true",
        help="List compiled oracle tests and exit")
    g_sel.add_argument(
        "--order", choices=["default", "fast", "alpha", "random", "reverse"],
        default="default",
        help="Test execution order (default: default)")

    g_exec = parser.add_argument_group("execution")
    g_exec.add_argument(
        "-j", "--jobs", type=int, default=1, metavar="N",
        help="Run N tests in parallel (default: 1)")
    g_exec.add_argument(
        "-t", "--timeout", type=float, default=10.0, metavar="SEC",
        help="Per-test execution deadline in seconds (default: 10)")

    g_out = parser.add_argument_group("output and reporting")
    g_out.add_argument(
        "-l", "--log-dir", default=None, metavar="DIR",
        help="Save per-test output into this directory")
    g_out.add_argument(
        "--format", choices=["text", "json", "junit"], default="text",
        help="Report format, one of text, json or junit (default: text)")
    g_out.add_argument(
        "--output", default=None, metavar="FILE",
        help="Write the json or junit report to FILE instead of stdout")

    g_other = parser.add_argument_group("other")
    g_other.add_argument(
        "-h", "--help", action="help", default=argparse.SUPPRESS,
        help="Show this help message and exit")
    return parser


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.jobs < 1:
        sys.exit("--jobs must be at least 1")
    if args.timeout <= 0:
        sys.exit("--timeout must be positive")
    if args.output and args.format == "text":
        sys.exit("--output requires --format json or --format junit")

    runner = args.runner
    if not os.path.isfile(runner) or not os.access(runner, os.X_OK):
        sys.exit(
            f"Oracle runner not found or not executable: {runner}\n"
            "Build it with 'make virtio-oracle'.")

    all_tests, test_info, _meta = get_test_list(runner)
    if args.list:
        cols = reporting.terminal_width(sys.stdout)
        for line in reporting.format_test_list(test_info, cols=cols):
            print(line)
        return 0

    oracle_path = args.oracle or os.environ.get("LEAN_VIRTIO_ORACLE")
    if not oracle_path:
        sys.exit("Pass --oracle PATH or set LEAN_VIRTIO_ORACLE.")
    if not os.path.isfile(oracle_path) or not os.access(oracle_path, os.X_OK):
        sys.exit(f"Oracle binary not found or not executable: {oracle_path}")

    if args.tests:
        selected, unknown = cli.canonicalize_tests(args.tests, all_tests)
        if unknown:
            sys.exit(f"Unknown test(s): {', '.join(unknown)}")
    else:
        selected = list(all_tests)

    selected = session.order(selected, args.order)
    work_items = [[name] for name in selected]

    process.install_termination_as_interrupt()

    machine_report = args.format != "text"
    human = sys.stderr if (machine_report and not args.output) else sys.stdout
    print(f"Running {len(selected)} test(s) against oracle {oracle_path}\n",
          file=human)

    if args.log_dir:
        os.makedirs(args.log_dir, exist_ok=True)

    lock = threading.Lock()
    stopped = threading.Event()
    report = session.Session(
        test_info, selected, tag=TAG, triage=security_triage,
        human=human, console=False, log_dir=args.log_dir, lock=lock)

    def run_item(item):
        return run_test(
            runner, oracle_path, item[0], args.timeout,
            singleport=args.singleport, no_emerg=args.no_emerg, stop=stopped)

    try:
        report.run(work_items, run_item, lambda res: res,
                   jobs=args.jobs, total=len(selected), stop=stopped)
    except KeyboardInterrupt:
        report.clear()
        print("\nInterrupted.", file=human)
    finally:
        report.clear()
        process.kill_all_processes()

    exit_status = report.summary()

    if machine_report:
        doc = outcome.results_doc(
            report.results, test_info, tool="virt-villain",
            backend="oracle", vmm=oracle_path, tag=TAG, triage=security_triage)
        rendered = (outcome.format_json(doc) if args.format == "json"
                    else outcome.format_junit(doc))
        if args.output:
            with open(args.output, "w", encoding="utf-8") as fh:
                fh.write(rendered + "\n")
            print(f"Wrote {args.format} report to {args.output}", file=human)
        else:
            sys.stdout.write(rendered + "\n")

    return exit_status


if __name__ == "__main__":
    sys.exit(main())
