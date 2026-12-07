#!/usr/bin/env python3
"""hakuX-Boosted: the job summaries of the translator tests.

    summary.py job <results.tsv> [<failures.tsv>] [--title TEXT]
        One job's runs (run-matrix.sh's RESULTS and FAILURES files) as a
        Markdown table with each run's time, and what failed.

    summary.py all <matrix.txt> <directory> --group ENV:LINES:N ...
                   [--out combined.tsv]
        Every job's results-*.tsv and failures-*.tsv files together, one row
        per line of the matrix, and the check that the jobs between them ran
        every line on every part of the suites, as the single job did. Each
        --group is one set of jobs: ENV native or qemu, LINES the matrix
        lines they run (4k: those without "#16k", 16k: those with it, all),
        N the number of parts (jobs) the suites were dealt to. Every job of a
        group runs the reference and its second run on its part, then its
        lines. Exits 1 when a line failed, was not run or is missing.

Markdown goes to standard output.
"""
import argparse
import collections
import glob
import os
import sys

COLUMNS = ["label", "env", "pages", "part", "suites", "result", "seconds",
           "run", "passed", "failed", "selfcheck", "compared", "differ",
           "unfinished", "lines"]
COUNTS = COLUMNS[7:14]


def read_results(path):
    rows = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            fields = line.rstrip("\n").split("\t")
            if len(fields) < len(COLUMNS) - 1 or line.startswith("#"):
                continue
            row = dict(zip(COLUMNS, fields))
            row.setdefault("lines", "all")
            row["seconds"] = float(row["seconds"] or 0)
            for c in COUNTS:
                row[c] = int(row[c] or 0)
            rows.append(row)
    return rows


def read_failures(path):
    out = []
    if not path or not os.path.exists(path):
        return out
    with open(path, encoding="utf-8") as f:
        for line in f:
            fields = line.rstrip("\n").split("\t")
            if len(fields) >= 5:
                out.append(fields[:6] + [""] * (6 - len(fields[:6])))
    return out


def md(text):
    return str(text).replace("|", "\\|")


def failures_section(failures, limit=150):
    lines = []
    if not failures:
        return lines
    lines.append("")
    lines.append(f"### What failed ({len(failures)} entries"
                 + (f", the first {limit}" if len(failures) > limit else "") + ")")
    lines.append("")
    lines.append("| Line | Where | Part | Kind | Test or process | Detail |")
    lines.append("|---|---|---|---|---|---|")
    for label, env, part, kind, what, detail in failures[:limit]:
        lines.append(f"| {md(label)} | {env} | {part} | {kind} | `{md(what)}` | {md(detail)} |")
    return lines


def job(args):
    rows = read_results(args.results)
    failures = read_failures(args.failures)
    out = [f"## {args.title}" if args.title else "## Translator tests", ""]
    if not rows:
        out.append("No run was recorded (the job stopped before the reference ended).")
        print("\n".join(out))
        return 0
    total = sum(r["seconds"] for r in rows)
    bad = [r for r in rows if r["result"] not in ("pass", "no-suites")]
    out.append(f"{len(rows)} runs, {len(bad)} not passed, {total / 60:.1f} minutes of tests.")
    out.append("")
    out.append("| Run | Pages | Suites | Tests | Failed | Compared | Differ | Unfinished | Seconds | Result |")
    out.append("|---|---|---:|---:|---:|---:|---:|---:|---:|---|")
    for r in rows:
        result = r["result"] if r["result"] in ("pass", "no-suites") else f"**{r['result']}**"
        out.append(f"| {md(r['label'])} | {r['pages']} | {r['suites']} | {r['run']} | {r['failed']} "
                   f"| {r['compared']} | {r['differ']} | {r['unfinished']} | {r['seconds']:.1f} | {result} |")
    out += failures_section(failures)
    print("\n".join(out))
    return 0


def parse_matrix(path):
    lines = []
    with open(path, encoding="utf-8") as f:
        for raw in f:
            parts = raw.rstrip("\n").split(";", 2)
            label = parts[0].strip()
            if not label or label.startswith("#") or len(parts) < 3:
                continue
            flags = parts[2]
            lines.append((label, parts[1].strip(), "16k" if "#16k" in flags else "4k"))
    return lines


def parse_group(text):
    try:
        env, lines, n = text.split(":")
        n = int(n)
    except ValueError:
        raise argparse.ArgumentTypeError(f"--group wants ENV:LINES:N, not {text}")
    if env not in ("native", "qemu") or lines not in ("4k", "16k", "all") or n < 1:
        raise argparse.ArgumentTypeError(f"--group wants ENV:LINES:N, not {text}")
    return env, lines, n


def everything(args):
    rows = []
    for path in sorted(glob.glob(os.path.join(args.directory, "**", "results-*.tsv"), recursive=True)):
        rows += read_results(path)
    failures = []
    for path in sorted(glob.glob(os.path.join(args.directory, "**", "failures-*.tsv"), recursive=True)):
        failures += read_failures(path)

    by_key = collections.defaultdict(dict)
    duplicates = []
    for r in rows:
        k, n = r["part"].split("/")
        key = (r["label"], r["env"], r["lines"], r["pages"], int(n))
        if int(k) in by_key[key]:
            duplicates.append(r)
        by_key[key][int(k)] = r

    matrix = parse_matrix(args.matrix)
    refs = []
    lines_expected = []
    for env, lines, n in args.group:
        refs.append(("reference", env, lines, "4k", n))
        refs.append(("reference-again", env, lines, "4k", n))
        for label, _suites, pages in matrix:
            if lines in (pages, "all"):
                lines_expected.append((label, env, lines, pages, n))
    expected = refs + lines_expected

    table = []
    for label, env, lines, pages, n in expected:
        parts = by_key.get((label, env, lines, pages, n), {})
        missing = [k for k in range(n) if k not in parts]
        got = list(parts.values())
        sums = {c: sum(r[c] for r in got) for c in COUNTS}
        results = collections.Counter(r["result"] for r in got)
        if results["fail"]:
            verdict = "FAILED"
        elif results["skipped"]:
            verdict = "NOT RUN"
        elif missing:
            verdict = "MISSING"
        elif sums["run"] == 0:
            verdict = "NO TESTS"
        else:
            verdict = "passed"
        slowest = max((r["seconds"] for r in got), default=0.0)
        spent = sum(r["seconds"] for r in got)
        table.append((label, env, pages, n, missing, sums, slowest, spent, verdict))

    unexpected = sorted({k[:4] for k in by_key if k not in set(expected)})
    run_labels = {e[0] for e in lines_expected}
    uncovered = [label for label, _s, _p in matrix if label not in run_labels]

    line_rows = table[len(refs):]
    lines_ok = sum(1 for t in line_rows if t[8] == "passed")
    refs_ok = all(t[8] == "passed" for t in table[:len(refs)])
    holes = [t for t in table if t[4]]
    covered = not holes and not unexpected and not uncovered
    groups = "; ".join(f"{env}, the {lines} lines, {n} parts" for env, lines, n in args.group)
    out = ["## Translator tests: every job together", ""]
    out.append(f"**{lines_ok} of {len(line_rows)} matrix runs passed; the references "
               f"{'passed' if refs_ok else 'did not pass'}.** Jobs: {groups}.")
    out.append("")
    if covered:
        out.append("Coverage: every line of the matrix has a result from every part of the suites "
                   "(the same lines on the same suites as the single job ran).")
    if holes:
        out.append(f"**Coverage hole: {len(holes)} runs lack a result from some part** "
                   "(a job that did not finish, was cancelled, or ran another matrix).")
    if uncovered:
        out.append("**Lines no job group runs:** " + ", ".join(md(l) for l in uncovered))
    if unexpected:
        out.append("")
        out.append("Results for runs the groups do not expect: "
                   + ", ".join(f"{md(l)} ({e}, {li} lines, {p})" for l, e, li, p in unexpected))
    if duplicates:
        out.append("")
        out.append(f"{len(duplicates)} results came twice for the same part (the later one is used).")
    out.append("")
    out.append("| Line | Where | Parts | Tests | Failed | Compared | Differ | Unfinished "
               "| Slowest part (s) | All parts (s) | Result |")
    out.append("|---|---|---|---:|---:|---:|---:|---:|---:|---:|---|")
    for label, env, pages, n, missing, s, slowest, spent, verdict in table:
        where = env if pages == "4k" else f"{env}, {pages}"
        parts = f"{n - len(missing)}/{n}"
        shown = verdict if verdict == "passed" else f"**{verdict}**"
        out.append(f"| {md(label)} | {where} | {parts} | {s['run']} | {s['failed']} | {s['compared']} "
                   f"| {s['differ']} | {s['unfinished']} | {slowest:.0f} | {spent:.0f} | {shown} |")
    out += failures_section(failures, limit=300)
    print("\n".join(out))

    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write("\t".join(["label", "env", "pages", "parts", "missing"] + COUNTS
                              + ["slowest", "spent", "verdict"]) + "\n")
            for label, env, pages, n, missing, s, slowest, spent, verdict in table:
                f.write("\t".join([label, env, pages, str(n), ",".join(map(str, missing))]
                                  + [str(s[c]) for c in COUNTS]
                                  + [f"{slowest:.1f}", f"{spent:.1f}", verdict]) + "\n")

    ok = covered and all(t[8] == "passed" for t in table)
    return 0 if ok else 1


def main():
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="cmd", required=True)
    j = sub.add_parser("job")
    j.add_argument("results")
    j.add_argument("failures", nargs="?")
    j.add_argument("--title")
    a = sub.add_parser("all")
    a.add_argument("matrix")
    a.add_argument("directory")
    a.add_argument("--group", type=parse_group, action="append", required=True)
    a.add_argument("--out")
    args = p.parse_args()
    if args.cmd == "job":
        if not os.path.exists(args.results):
            print(f"## {args.title or 'Translator tests'}\n\nNo results file: the job stopped "
                  "before the reference ended.")
            return 0
        return job(args)
    if not os.path.isdir(args.directory):
        print(f"## Translator tests: every job together\n\nNo results were downloaded "
              f"({args.directory} is missing): no job got as far as its reference.")
        return 1
    return everything(args)


if __name__ == "__main__":
    sys.exit(main())
