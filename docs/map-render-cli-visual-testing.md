# Agent-Assisted Visual Testing with MapRenderCLI

This guide describes how an agent should use `MapRenderCLI` to generate images
for manual visual testing. It defines stable conventions and selection
principles rather than a fixed catalog of scenes. Rendered images and PDFs are
review artifacts, not automated golden-image tests.

For CLI flags, layer JSON, camera configuration, and fixture loading, see the
[MapRenderCLI reference](../ios/cli/README.md).

## Scope

Use this workflow when a change affects map rendering, terrain, camera
projection, layer ordering, depth, visibility, or another behavior that is
best reviewed in images. The agent should choose scenes that exercise the
change under review. Do not maintain a permanent list of coordinates, dates,
PR numbers, or output files in this guide.

The repository is the source of truth for the rendering tool. Generated media
should normally be written outside the repository and must not be committed
unless explicitly requested.

## Default image profile

Unless the request specifies another format, use these defaults:

- PNG still images.
- An iPhone portrait reference canvas of `1179 x 2556` pixels.
- The complete image is preserved without cropping or stretching.
- One file per scene, camera mode, and requested visualization variant.
- `color` output for normal appearance; diagnostic output modes only when they
  help answer the question under review.
- 3D rendering for terrain, horizon, solar-path, and pose-camera checks.
- A stable clear color across images that are intended for comparison.

Use landscape or another resolution only when the behavior under review needs
it. Record deviations in the handoff report.

## Agent workflow

### 1. Resolve the exact source state

For a pull request, read its current head branch, head commit, and base from
GitHub. Do not copy these values from an older document or output directory.

```sh
gh pr view <pr-number> \
  --json number,title,headRefName,headRefOid,baseRefName,url
```

Record the current branch and working-tree status before doing anything else.
Prefer a detached temporary worktree so rendering cannot disturb unrelated
changes in the user's checkout.

```sh
git status --short --branch
git fetch origin <head-branch>
git worktree add --detach /tmp/map-render-pr-<pr-number> <head-commit>
```

Never switch to or modify a primary branch merely to create test renderings.

### 2. Build the CLI from that state

Use a task-specific scratch directory and build the CLI from the exact source
being reviewed.

```sh
swift build \
  --package-path /tmp/map-render-pr-<pr-number> \
  --scratch-path /tmp/map-render-pr-<pr-number>-build \
  --product omm-render
```

A successful build only proves that the executable was built. It does not
prove that rendering succeeded or that the result is visually correct.

### 3. Select useful scenes

Choose a small, diverse set that exposes the behavior under review. Four to
eight scenes are usually enough for one focused question. Add more only when
they cover a materially different geometry, camera configuration, or failure
mode.

For Swiss mountain and terrain work, useful scene categories include:

- A broad alpine panorama with several depth layers.
- A valley or basin with a clear mountain horizon.
- A nearby steep slope that occupies a large part of the image.
- A summit-level or ridge-level view with grazing geometry near the horizon.
- A terrain-heavy view with little sky and a sky-heavy view with distant
  terrain.
- A low-angle pose camera and an orbit camera when camera mode may affect the
  result.
- Foreground terrain covering geometry that remains visible elsewhere on the
  screen.
- For time-dependent features, meaningfully different seasons or sun heights.

Good Swiss regions include the Bernese Oberland, Valais, Engadin, and Central
Switzerland. They are suggestions, not required locations. The agent should
select specific viewpoints based on the feature and available data.

Avoid several scenes that differ only cosmetically. Prefer one scene that
clearly exercises an edge case over many nearly identical views.

### 4. Render and retain evidence

Use the CLI configuration and layer inputs needed by the feature. Store the
inputs or the final invocation alongside the output when another person must
be able to reproduce the result, but do not turn an exploratory scene into a
permanent repository fixture by default.

Use descriptive filenames such as:

```text
pr<pr-number>-<short-scene>-<orbit|pose>-<variant>.png
```

Keep previous material results instead of silently overwriting them. A new
directory or an `.old` suffix makes it clear which evidence belongs to which
run.

If the request includes an expected visual trajectory or behavior, write that
expectation before inspecting the image. Describe it relative to the image
(`left`, `right`, `top`, `bottom`, `foreground`, `behind the ridge`) and derive
it from the configured location, time, and camera orientation rather than from
the rendered output.

### 5. Validate visually

Before reporting success, verify all of the following:

- Every requested image exists, is non-empty, and has the expected dimensions.
- The render log contains no exhausted retries, fatal resource errors, or
  timeouts.
- At least one representative normal scene and every suspected edge case were
  inspected at full resolution.
- Layer ordering, occlusion, continuity, geometry, and styling behave as
  expected for the feature.
- Apparent problems are classified as renderer, source-data, resource-loading,
  or presentation/PDF artifacts.
- A white, empty, or partially loaded image is not accepted as a visual pass.

For a trajectory such as a solar path, check that it remains continuous across
the horizon and visible screen bounds. Styling variants may demonstrate that
configuration works, but geometry and plausibility remain the primary review
subject.

### 6. Report and restore

The final handoff should state:

- PR or source branch, base, and exact commit SHA.
- The scene categories and visualization variants that were rendered.
- Image count and resolution.
- Output directory and optional PDF path.
- Important visual observations and unsupported configurations.
- Whether the original checkout and branch were restored and remain clean.

Remove a temporary worktree when it is no longer needed. If the main checkout
was used, return to its original branch and preserve all unrelated changes.

## Optional comparison PDF

Create a PDF only when it makes review or sharing easier. PNG files remain the
primary evidence. A useful PDF keeps the same scene ordering throughout,
preserves the full portrait image, and places directly comparable variants in
consistent columns. Keep captions short and focused on the behavior under
review.

PDF generation must not hide or repair rendering defects. Verify page count,
page dimensions, image pairing, clipping, and representative pages before
delivery.

## What should not be fixed in this guide

Do not add:

- A current PR stack or hard-coded branch SHAs.
- A mandatory catalog of exact coordinates and camera poses.
- One-off dates, styles, or layer URLs from a particular investigation.
- Generated images or PDFs as permanent repository history by default.
- Claims that a build or command exit code constitutes visual verification.

Those details belong to the individual rendering task and its handoff.
