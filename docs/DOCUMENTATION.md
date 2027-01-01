# SSD1315 Documentation Map

## Maintained Documents

- [README.md](../README.md): public API, usage, build, and validation commands.
- [CHANGELOG.md](../CHANGELOG.md): release-facing summary of public changes.
- [CONTRIBUTING.md](../CONTRIBUTING.md): architecture, documentation, and validation expectations.
- [SECURITY.md](../SECURITY.md): supported-release and reporting policy.
- [AGENTS.md](https://github.com/janhavelka/SSD1315/blob/main/AGENTS.md): repository engineering rules.
- [RELEASING.md](RELEASING.md): release preparation, exact-commit CI, tagging, and publication.
- `examples/README.md`: how to use the diagnostic console.
- [IDF_PORT.md](IDF_PORT.md): ESP-IDF component and native example notes.
- [SSD1315_CONTROLLER_REFERENCE.md](SSD1315_CONTROLLER_REFERENCE.md): controller command, timing, power-sequence,
  GDDRAM, and Wisevision module facts the driver relies on.
- [SSD1315_HIL_RUNBOOK.md](SSD1315_HIL_RUNBOOK.md): how to test a board: wiring, bench file, both plans,
  and what a person must do by hand.
- [SSD1315_HARDWARE_VALIDATION.md](SSD1315_HARDWARE_VALIDATION.md): dated hardware evidence, setup and artifact
  identity, measured outcomes, limitations, and remaining qualification work.

## Source Evidence

- [SSD1315 datasheet](https://github.com/janhavelka/SSD1315/blob/main/docs/SSD1315_datasheet.pdf): controller datasheet.
- [Wisevision module specification](https://github.com/janhavelka/SSD1315/blob/main/docs/Wisevision_X096-2864KSWPG01-H30_module_spec.pdf): module reference.
- [extracted-md inventory](https://github.com/janhavelka/SSD1315/blob/main/docs/extracted-md/00_document_inventory.md): compact notes extracted from the PDFs; shipped in release
  packages.
- [pdf-extracted-md](https://github.com/janhavelka/SSD1315/tree/main/docs/pdf-extracted-md): full extracted PDF text for repository-local search;
  excluded from release packages together with the PDFs.

## Historical Reviews

Finding 1 from the [December 2026 functional audit](https://github.com/janhavelka/SSD1315/blob/fdde817c4ac88b404de1e7f75dd8eef104ce9b69/docs/functional-audit-2026-12-25.md)
is resolved. The [implementation prompt](https://github.com/janhavelka/SSD1315/blob/fdde817c4ac88b404de1e7f75dd8eef104ce9b69/docs/prompts/01-fix-filled-circle-symmetry.md)
and original reproduction are archived in Git history. Before the fix, four
of the five new native tests failed. For a radius of 1 at (10, 10), byte 137
stayed at `0x00` after drawing and `0xFF` after erasing. After the fix, all
162 native tests passed. The new cases verify the expected `0x04` and `0xFB`
values, symmetry at radii 1–4, one-page rendering, edge clipping and dirty
pages. These checks cover the host framebuffer only.

The completed [retained-branch review and P2-T verification](https://github.com/janhavelka/SSD1315/blob/c2ca9e9a49c4959653c8570e3f7266cec7b493c0/docs/RETAINED_BRANCH_AUDIT.md)
are archived in Git history, including the resolution commits, exact CI results
and original prompt links. P2-T is resolved. The remaining Q1 hardware
qualification work is maintained in
[the hardware ledger](SSD1315_HARDWARE_VALIDATION.md).

## Rules

- Public symbol contracts live beside declarations in `include/ssd1315/`.
  README summarizes usage and behavior; supporting documents do not repeat it.
- Hardware claims name the exact setup, revision, command coverage, fault
  cases, and duration. Serial HIL records command completion and
  firmware-reported transport outcomes; it does not prove visual correctness,
  fault recovery, retention, reset wiring, or long-duration field behavior. Use
  `Not run` for anything not executed.
- Completed task prompts, audit diaries, build transcripts and implementation
  plans belong in Git history or local artifacts. Preserve their useful API
  contracts in public headers/guides and measured hardware evidence in the
  validation ledger before removing standalone work reports.
- `doxygen Doxyfile` checks public headers and maintained Markdown with warnings
  treated as errors. Install Doxygen and Graphviz; source extracts are retained
  for reference and excluded from generated API pages.
- Generated output (`docs/doxygen/`, `.pio/`, `hil_logs/`, package archives)
  is never committed.
