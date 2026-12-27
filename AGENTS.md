# EVerest: Agent Guidelines

Guidance for AI coding agents working in `EVerest`, the mono-repository formerly named
`everest-core`: runtime manager, modules, shared libraries, interface definitions, test
infrastructure. C++ primary, plus Python, Rust and JavaScript. CMake, any generator;
CI also builds with Bazel.

Libraries that once lived in separate `lib*` repositories are now in-tree under
`lib/everest/` and are edited in place; there is no upstream repository to mirror them
to. A few EVerest components are still external dependencies in `dependencies.yaml`.

Contributor policy (licensing, DCO, review, and the project's position on AI-generated
contributions) is in `docs/source/project/contributing.rst`. This file covers mechanics
only: build, run, test, code generation, and invariants.

## Documentation

Prefer project docs over your own assumptions, and cite them. When docs and the tree
disagree, the tree wins: manifests, `interfaces/*.yaml` and code describe current
behavior, docs describe intent. Say so when you find the two diverging.

Docs are rendered at <https://everest.github.io>, starting with the
[Getting Started Guides](https://everest.github.io/nightly/how-to-guides/getting-started/index.html).
Sphinx sources are under `docs/source/`: `explanation/` for concepts, `how-to-guides/`
for recipes. Per-module docs are at `modules/<Category>/<Module>/docs/index.rst`.

Deprecated and experimental public API components are recorded in
`docs/source/project/releases/deprecations.yaml` and `experimental.yaml`; the index pages
render these files, so a deprecation or an experimental component is an entry there.

Docs are updated in the same change as the code they describe. After changing a
module's public behavior (interface or type YAML, config keys, state machines, error
semantics), check the module's `docs/index.rst` and any `docs/source/` page describing
that behavior, and fix what went stale. Libraries document themselves in
`lib/everest/<lib>/README.md` and their own doc trees (`docs/` usually, `doc/` in
libocpp); internal library changes count too when they touch documented behavior. A
libocpp change that implements or fixes a numbered OCPP 2.x functional requirement also
updates its row in `lib/everest/ocpp/doc/v2/ocpp_2x_status.md`. When
a change to build, run, test or codegen mechanics makes this file wrong, fix it here.
Put new detail in the docs that own it, and add a pointer here only when agents would
otherwise miss it.

Building the manual: configure with `-DEVEREST_BUILD_DOCS=ON` and build the target
`trailbook_everest`; the site lands in `build/docs/trailbook_everest_build/<instance>/`.
Rebuilds are incremental: Sphinx keeps its environment in `build/docs/sphinx_doctrees/`
(delete it to force a full read), reference pages regenerate only when their own inputs
change, and generated pages whose input disappeared are removed at configure time.
`-DEVEREST_SKIP_BUILD_API_DOC=ON` leaves out the EVerest API reference; a stub page takes
the place of its index so the toctree and links still resolve.

## Build

`make build`, `make test` and `make lint` do not exist here.

```bash
cmake -S . -B build \
  -DCMAKE_INSTALL_PREFIX=./build/dist \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DBUILD_TESTING=ON \
  -DEVEREST_ENABLE_COMPILE_WARNINGS=ON
cmake --build build --target install
```

Pass `-j` yourself, since generator defaults are either the whole machine or a single
job. When several agents share a host, cap the total to the core count.

Dependencies are pinned in `dependencies.yaml` and fetched by edm at configure time;
`-DDISABLE_EDM=ON` uses system packages. Configure generates a development ISO 15118
PKI into the gitignored `config/certs` tree, but never with `DISABLE_EDM`, so packaging
builds do not ship its keys; a failed generation fails configure. Conditions and
outputs are in `cmake/assets/iso15118-pki/README.md`.

To iterate faster, build one module (`cmake --build build --target OCPPmulti`) or skip
heavy ones with `-DEVEREST_EXCLUDE_MODULES="EvseSlac;Evse15118D20"`, quoting the
list. `cmake -LH build` lists all options; the one easiest to miss is
`EVEREST_ENABLE_COVERAGE`, OFF.

The root `.clang-tidy` applies to the whole tree. Configure writes the compile database
`build/compile_commands.json` unless `CMAKE_EXPORT_COMPILE_COMMANDS` is set OFF, by `-D`
or by the environment variable of that name. Check selected files against it with
`run-clang-tidy -p build <file regex>` from the repository root; CMake's own
`-DCMAKE_CXX_CLANG_TIDY=clang-tidy` checks every compiled file, dependencies included.

Rust modules (`modules/**/Rs*`) build only with `-DEVEREST_ENABLE_RS_SUPPORT=ON`. CMake
runs cargo on the workspace `modules/Cargo.toml`, selecting the modules it builds with
`-p`, so a new Rust module must be listed in that workspace's `members`. The target
directory and the generated cargo config (linker, jobs) live in `build/rust_workspace`;
cargo builds in release profile for every build type but Debug. Cross builds set
`EVEREST_RS_TARGET_TRIPLE` and `EVEREST_RS_LINKER`; the defaults are
`<CMAKE_SYSTEM_PROCESSOR>-unknown-linux-gnu` and `CMAKE_CXX_COMPILER`.
`modules/Cargo.lock` pins the crates for Bazel, CMake and Yocto alike, so editing a
Rust module's `Cargo.toml` also means updating the lock file and the Yocto crate list,
as `docs/source/explanation/linux-yocto/building-yocto.rst` describes.
`bazel test //yocto:rust_pins_test` checks that they agree.

The Yocto layers `yocto/<release>/meta-everest` build everest-core from this tree. Recipes
and classes they share live in the layer `yocto/meta-everest-common`, which a
meta-everest layer adds itself unless `bblayers.conf` lists it (an extensible SDK's does);
a meta-everest layer keeps only its backports and release-specific recipes. Shared recipes
refer to `${UNPACKDIR}`, never `${WORKDIR}`, and fetch git sources with
`;destsuffix=${BP}` and no `S` of their own (wrynose rejects `S = "${UNPACKDIR}/git"`);
kirkstone and scarthgap default `UNPACKDIR` to `${WORKDIR}` in their `layer.conf`.
The `rust` PACKAGECONFIG needs Rust 1.86 or newer, on kirkstone
and scarthgap the meta-lts-mixins `<release>/rust` layer, see
`docs/source/explanation/linux-yocto/building-yocto.rst`.

## Running

Generated run scripts are the simplest entry point:

```bash
ls build/run-scripts/                 # every generated configuration
build/run-scripts/run-sil.sh          # AC software-in-the-loop
```

Each wraps the manager with the environment it needs (template
`cmake/assets/run_template.sh.in`). By hand, set the same three things:

```bash
LD_LIBRARY_PATH=<prefix>/<libdir>:$LD_LIBRARY_PATH \
  ./build/dist/bin/manager --prefix <prefix> --config <full path to config yaml>
```

`<libdir>` is `lib` or `lib64`, following `CMAKE_INSTALL_LIBDIR`. `--config` also takes
an extensionless name, looked up in the installed config directory. `--check` validates
a config and exits 0 on success. Manager settings (paths, MQTT broker, telemetry) come
from `--settings <file>` (schema `lib/everest/framework/schemas/settings.yaml`); the
config's `settings:` block is deprecated and ignored when `--settings` is given.

Logging is one Boost.Log config for the whole system, not per module: the manager reads
`<prefix>/etc/everest/default_logging.cfg` (`cmake/assets/logging.ini` renamed at
install; `--log_config` overrides). Per-module verbosity is a filter in that file:

```ini
Filter="(%Process% contains OCPPmulti and %Severity% >= DEBG) or %Severity% >= INFO"
```

Without the `or` clause, other modules go silent. Severities: DEBG, INFO, WARN, ERRO,
CRIT.

## Testing

```bash
cd build && ctest --output-on-failure
cd build && ctest -N                  # list registered names before filtering
cd build && ctest -R <regex>
```

`ctest -R` matches **registered test names, not build targets**, and the two often differ
in case and spelling. List with `ctest -N` first. Coverage needs
`-DEVEREST_ENABLE_COVERAGE=ON`; the `everest-core_create_coverage` target writes
`build/everest-core_create_coverage/index.html`.

CI runs the unit tests in parallel (`ctest -j "$(nproc)"` in
`.ci/build-kit/scripts/run_unit_tests.sh`), so a test must not depend on running alone.
Prefer port 0 and per-test temporary directories. Tests that share a fixed resource (a
port, a file path, a PKI or database directory) get a common `RESOURCE_LOCK`, as the libtls
tests do with `tls_pki`; a test that must not run next to any other gets
`RUN_SERIAL`, as the iso15118 tests on the fixed port 50000 do. With
`catch_discover_tests` or `gtest_discover_tests`, set them through `PROPERTIES` so they
apply to every discovered test. Check new tests with `ctest -j` locally.

Integration tests use pytest through the unified runner `tests/run-tests.sh`, against a
built and installed prefix. The runner installs the OCPP certificate and component-config
fixtures itself but not the venv, so activate `build/venv` first:

```bash
. build/venv/bin/activate
./tests/run-tests.sh core            # suites: all, integration, core, framework,
                                     # asyncapi, ocpp, ocpp16, ocpp201, ocpp21, eebus
./tests/run-tests.sh ocpp201 -k authorization   # -k filters; -- passes args to pytest
```

OCPP suites also need the pip packages built into the venv once:
`everestpy_pip_install_dist` and `everest-testing_pip_install_dist`
(`cmake --build build --target <name>`).

The OCPP Plug and Charge tests load the installed `libcbv2g_json_wrapper.so`;
keep `EVEREST_BUILD_APPLICATIONS=ON` (the default) when building their prefix.
`tests/README.md` covers the suite prerequisites and what `test_exi_generator.py` checks.

ISO 15118 has no dedicated suite. It is covered by `tests/core_tests/smoke_tests.py`
(AC and DC end to end), CSMS-side helpers in
`tests/ocpp_tests/test_sets/validations.py`, and the unit tests of `lib/everest/iso15118`.

The stdlib-only Python package `applications/himalayas_record` has unittest suites in its
`tests/`, which run against the installed package. The Lint workflow runs them as:

```bash
python3 -m venv /tmp/himalayas && /tmp/himalayas/bin/pip install ./applications/himalayas_record
/tmp/himalayas/bin/python -I -m unittest discover -s applications/himalayas_record/tests -v
```

Public API compatibility (`tests/compat/`, see its README): the contract diff needs no build
and runs on every PR against the merge base, and on scheduled runs against the latest release
tag. On a `stable/*` branch nothing but experimental components may change.

```bash
python3 tests/compat/contract/compat_contract.py check --base 2026.10.0 --tree .
python3 -m pytest tests/compat/contract           # rule unit tests
```

What no release ships yet may change freely. A breaking change in the released public API
is accepted only for a component that the latest release lists in `deprecations.yaml` or
`experimental.yaml`, with the contract paths under `covers`. A deprecated component is
removed only once the CMake project version has reached the `earliest_removal` of its
entry.

## Architecture

Each module is an independent process. It declares the interfaces it provides and
requires in `manifest.yaml`, is wired to other modules by a configuration YAML under
`config/`, and communicates only over MQTT through `everest-framework`. Contracts are
the source of truth for wiring: read `interfaces/*.yaml`, `types/*.yaml` and
`errors/*.yaml` before the C++. Lifecycle is `init()` then `ready()`, implemented per
provided interface in `*Impl.cpp`: subscribe in `init()`; call commands and publish in
`ready()` or later. Generated headers land under `build/generated/`.

```cpp
// modules/EVSE/EvseManager
r_bsp->subscribe_event([this](auto ev) {   // subscribe: init()
    p_evse->publish_ready(true);           // publishing from the callback: fine
});
p_evse->publish_ready(true);               // at init() top level: never
r_bsp->call_enable(true);                  // commands: ready() or later only
```

In a configuration YAML, a `connections` entry maps a requirement ID from the consuming
module's manifest to a `module_id` plus that module's `implementation_id`.

## Code generation with ev-cli

`ev-cli` turns `manifest.yaml`, `interfaces/*.yaml` and `types/*.yaml` into C++
scaffolding. It lives in-tree at `applications/utils/ev-dev-tools/`, installs into the
build venv, and the C++ templates are under `src/ev_cli/backends/cpp/templates/`, one
directory per output kind.

A file is ev-cli-managed if it carries `// ev@<uuid>:v1` markers. Content between paired
markers is yours; everything else is regenerated. This includes files that look
hand-written, notably `modules/<Category>/<Name>/<Name>.hpp`, which holds `struct Conf`.
Adding a config key to a manifest means regenerating, not editing the struct.

```bash
. build/venv/bin/activate
ev-cli mod update <Category>/<Name> --work-dir . --disable-clang-format -f
cmake -S . -B build     # codegen for build/generated/ runs at configure time
```

Traps:

- The module argument is a path relative to `modules/`, so `EVSE/EvseManager`, not a
  bare `EvseManager`. A bare name fails with `Could not open type definition file`.
- Regeneration is decided by mtime, not content. A target newer than its manifest is
  skipped with `Skipping <name> (up-to-date)`, so a recent edit makes ev-cli silently
  under-generate. Preview with `-d`, force with `-f`, and confirm the change landed.
- `--disable-clang-format` (used above): ev-cli formats with whatever clang-format is on
  `PATH`, not the version CI uses. Format afterwards (see Code style).
  `--clang-format-file` takes a directory, not a file.
- Editing `types/*.yaml` or `interfaces/*.yaml` fails `everest-core_API_serialize_tests`
  until the sha256 pins in
  `lib/everest/everest_api_types/tests/expected_{types,interfaces}_file_hashes.csv`
  are updated.

`ev-cli --help` lists the available actions; `--only which` lists the files an action
would touch.

## EVerest API specs (AsyncAPI)

`docs/source/reference/EVerest_API/*.yaml` feed the EVerest API client in
`applications/utils/everest-api-client/` and, through its `everest_api.docs_cli` entry
point, the API reference of the manual: a Sphinx page `reference/EVerestAPI/<name>.rst`
per spec, the index page listing them, and a stylesheet and script in
`_static/everest-api/` that `docs/conf.py.in` adds to those pages only. The docs build
runs that generator once for all specs into the trailbook instance source directory.
The generator validates every spec against the AsyncAPI 3.0 schema vendored in
`everest_api/schemas/`, so a malformed spec fails the docs build. After editing a spec,
the client or the generator, run the client's tests, which validate, load and render
every spec, build the pages with Sphinx (`-W`, skipped without Sphinx) and check links,
anchors and that nothing from a spec is dropped:

```bash
python3 -m pytest applications/utils/everest-api-client/tests
```

## Code style

Full C++ conventions: `docs/source/how-to-guides/c++-coding-guidelines.rst`.

- clang-format, LLVM base, 4-space indent, 120 columns (`.clang-format`). CI enforces it
  over `.hpp` and `.cpp` via `.github/workflows/job_lint.yml`, which excludes the ev-cli
  golden fixtures under `applications/utils/ev-dev-tools/tests/fixtures/golden`: those are
  compared byte for byte against unformatted generator output. Format changed files with
  the version CI uses:

  ```bash
  git diff --name-only --diff-filter=ACMR origin/main -- '*.cpp' '*.hpp' | \
    docker run --rm -i -v "$PWD:/source" -w /source \
      ghcr.io/everest/everest-ci/build-env-base:v1.6.0 xargs clang-format -i
  ```

  The tag tracks `ref_everest_ci` in `.github/workflows/on_pr.yaml`. A local clang-format
  also works, but versions differ in output; the container matches CI.
- PascalCase for classes and structs, `snake_case` for functions and methods,
  `m_`-prefixed `snake_case` for member variables, `snake_case` for library file names.
  No camelCase.
- `#pragma once` for include guards.
- `EVLOG_debug`, `EVLOG_info`, `EVLOG_warning`, `EVLOG_error` for logging.
- Comments are rare, short, and state only what the code cannot: a constraint, a spec
  reference, a non-obvious why. If the code can say it, let the code say it; prefer a
  better name or a smaller function over a comment.
- Return values and `std::optional` over exceptions for expected conditions.
- JavaScript and YAML: prettier, 2-space indent, single quotes (`.prettierrc.yaml`).
- GitHub workflows and actions: CI audits them with zizmor
  (`.github/workflows/job_zizmor.yaml`, config `.github/zizmor.yml`). Pass values to
  `run:` through `env:`, never as `${{ }}`; credential rules are in `.github/SECRETS.md`.

## Paths that surprise people

| Thing | Path | Note |
|---|---|---|
| OCPP 1.6, 2.0.1 and 2.1 | `modules/EVSE/OCPPmulti/` | one module serves all versions, selected by `Mode` |
| libocpp | `lib/everest/ocpp/` | in-tree |
| threading helpers | `lib/everest/util/` | `monitor` for shared state; prefer over raw `std::mutex` |
| transport and IO | `lib/everest/io/` | use its clients; prefer over raw `poll`/`epoll` |

## Invariants

- Never remove `// ev@<uuid>:v1` markers from `*Impl.cpp` or `CMakeLists.txt`.
- Never hand-edit ev-cli-managed content outside your own marker-delimited regions,
  `struct Conf` included. Regenerate instead.
- Never edit anything under `build/`, including `build/generated/`. It is overwritten.
- Never use `std::cout` or `fprintf` for logging.
- Never call `mod->r_*->call_*()` inside `init()`. Command calls belong in `ready()` or
  later.
- Never `publish_*()` or raise an error inside `init()` either. Neither is retained, so
  subscribers still in their own `init()` miss it.
- Never leak change context into comments: no plan or phase labels, no review or prompt
  references, no "new"/"now"/"previously" phrasing. Comments describe the code as it is,
  timelessly.
- Never skip formatting before proposing C++ changes. CI fails on it, see Code style.

## Contributing essentials

Full policy: `docs/source/project/contributing.rst`. The items agents get wrong most
often:

- Sign off every commit (`Signed-off-by`, DCO), enforced by
  `.github/workflows/job_dco-check.yaml`.
- New files need copyright and license headers, without years:

  ```cpp
  // SPDX-License-Identifier: Apache-2.0
  // Copyright Pionix GmbH and Contributors to EVerest
  ```

  Never add or bump years in existing notices, and never modify notices of other
  copyright holders or of third-party code.
- While review is open, do not rebase or force-push, so reviewers can see that feedback
  was addressed. Squashing to a single commit once approved is how changes land.
- Every contribution must be reviewed and understood by a human before submission.
- Releases, versioning and what counts as a breaking change:
  `docs/source/project/releases/releases-and-versioning.rst`.

Commit subjects and pull request titles follow Conventional Commits and name the affected
module, for example `fix(EvseManager): handle unplug during timed charging`. Changes land
as GitHub squash merges, so the pull request title becomes the commit subject and the
description becomes its body.

## Pull request descriptions

Pull request descriptions follow `.github/pull_request_template.md`: keep its `Why`,
`What`, `How was this tested` and `Checklist` sections, in that order, and drop the HTML
comments once filled in. Leave the checklist boxes unticked; ticking them is the human
submitter's statement, not the agent's.
