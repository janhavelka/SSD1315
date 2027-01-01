# Contributing

Thank you for considering contributing to this project!

## Quick Start

1. Read the [engineering rules](https://github.com/janhavelka/SSD1315/blob/main/AGENTS.md)
   and inspect the relevant [CI checks](https://github.com/janhavelka/SSD1315/blob/main/.github/workflows/ci.yml).
2. For an external contribution, fork and create a focused branch. For ongoing
   work in an existing checkout, fetch and inspect its upstream first; keep the
   work on its established branch and preserve unrelated changes.
3. Make the smallest coherent change and update public Doxygen/README contracts.
4. Run the validation appropriate to the change.
5. Add a Keep a Changelog entry under `[Unreleased]`.
6. Commit with a clear Conventional Commit message, then push and open a pull
   request.

## Guidelines

### Architecture And Code Style

- Keep `include/ssd1315/` and `src/` framework-neutral. Arduino, ESP-IDF,
  FreeRTOS, bus handles, pins, locks, reset, retry, and recovery policy belong
  in examples/adapters or the consuming application.
- Preserve the non-owning, synchronous, one-attempt transport contract.
- Return `Status` from new fallible public APIs; do not add exceptions, hidden
  allocation, logging, waits, retries, or background tasks to core.
- Keep `tick()` and cooperative polling bounded and allocation-free.
- The console is one source for Arduino and ESP-IDF, `examples/common/Ssd1315Console.cpp`:
  one table row and one short function for each command. Never edit the copies in
  `examples/common/testkit/`, `tools/testkit/` and `test/testkit/`.
- Follow `.clang-format`, use `constexpr` instead of constant macros, and prefer
  explicit state and ownership over speculative abstractions.
- Do not edit `include/ssd1315/Version.h` manually. `library.json` is the
  version source of truth; `python scripts/generate_version.py sync`
  regenerates the header, `idf_component.yml`, and the Doxyfile version
  (`bump patch|minor|major` and `set X.Y.Z` update `library.json` first).

### Documentation

- Add concise Doxygen to every public symbol, including units, ranges, return
  codes, I2C/timing effects, ownership, and threading restrictions.
- Update README behavior/API summaries and the `[Unreleased]` changelog when a
  public contract changes.
- Keep hardware claims in the validation ledger
  [docs/SSD1315_HARDWARE_VALIDATION.md](docs/SSD1315_HARDWARE_VALIDATION.md). Never infer visual,
  electrical, reset, fault, or soak success from host tests or serial ACK alone.
- Do not commit generated `docs/doxygen/`, `.pio/`, `hil_logs/`, or package
  archives.
- Use the [documentation map](docs/DOCUMENTATION.md) to find maintained guides.
  Completed task prompts belong in Git history after their contracts and
  verification evidence have been preserved in the maintained documents.

### Validation

Run focused local checks and record anything unavailable. Small documentation
or isolated low-risk changes do not need a remote CI dispatch. Substantial
behavior, API, build, dependency and release changes require terminal CI results
for the exact final commit; use the existing run before dispatching another.

On Windows, the repository wrapper selects the VS Code-managed PlatformIO Core
without relying on the username or shell `PATH`. On other operating systems,
replace `.\scripts\pio.cmd` with an existing `pio` command.
If the wrapper cannot find that installation, stop and report it; do not install
another PlatformIO Core.

Choose the applicable commands from the repository root:

```powershell
.\scripts\pio.cmd test -e native -e native_console
.\scripts\pio.cmd run -e esp32s3dev
.\scripts\pio.cmd run -e esp32s2dev
python tools/check_core_timing_guard.py
python tools/check_driver_tables.py
python tools/check_cli_contract.py
python tools/check_idf_example_contract.py
python tools/testkit/check_copy.py
python scripts/generate_version.py check
python -B tools/test_generate_version.py
python tools/testkit/check_results.py
python -B tools/test_ssd1315_plan.py
python -B tools/test_package_contents.py
python tools/run_ssd1315_hil.py --bench docs/hil/bench.example.json --dry-run --full
python tools/run_ssd1315_hil.py --bench docs/hil/bench.example.json --dry-run --full --plan picture
doxygen Doxyfile
git diff --check
```

A change of a console command also changes `test/test_console/session.txt` and the
list in `README.md`. Both are written again by the built test with `--write`, for
example `.pio\build\native_console\program.exe --write`. Read the difference before
you commit it.

A new or changed console command also needs its row in `COMMANDS` and a case in
`tools/run_ssd1315_hil.py`. `python tools/test_ssd1315_plan.py <part of a name>` runs only
some of the boards and faults.

Changes to packaging should also run `.\scripts\pio.cmd pkg pack` on Windows
(or `pio pkg pack` elsewhere), followed by
`python tools/check_package_contents.py`; remove the generated archive after
validation. Native ESP-IDF changes need the real example build described in
[the IDF guide](docs/IDF_PORT.md); Arduino builds and static guards do not replace
it. Report physical HIL results separately from host tests and compilation.

Follow [the release guide](docs/RELEASING.md). Check CI for every release
commit, tag the exact verified commit and wait for the tag's own CI run to
pass before publishing.

### Commits

- Use [Conventional Commits](https://www.conventionalcommits.org/) format:
  - `feat:` new feature
  - `fix:` bug fix
  - `docs:` documentation only
  - `refactor:` code change that neither fixes a bug nor adds a feature
  - `test:` adding or updating tests
  - `chore:` maintenance tasks

### Pull Requests

- Keep the change focused and preserve unrelated work.
- Stage only the files or hunks belonging to the contribution.
- Explain public API/behavior changes and compatibility impact.
- List exact tests/builds run and explicit gaps.
- Include representative hardware evidence only when it was actually captured.
- Ensure CI passes before merge.

### What We Accept

- Bug fixes
- Documentation improvements
- Performance improvements (with benchmarks)
- New examples (if they demonstrate a common use case)

### What We Probably Won't Accept

- Breaking API changes without discussion
- Heavy dependencies
- Platform-specific code in the library core
- Features that add heap allocations in steady state

## Questions?

Open a GitHub Discussion or Issue for questions.
