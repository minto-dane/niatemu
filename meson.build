project('niatemu', 'c',
  version: '0.1.49',
  default_options: [
    'c_std=c17',
    'warning_level=3',
    'werror=true',
    'optimization=2',
    'b_ndebug=if-release',
  ],
)
add_project_arguments('-DNIATEMU_VERSION="' + meson.project_version() + '"', language: 'c')


cc = meson.get_compiler('c')

# maximal warning surface, all promoted to errors below: every diagnostic
# the compiler can produce is a build failure, not a note in a log nobody
# reads. exceptions are documented individually — never stylistic noise
warning_flags = cc.get_supported_arguments([
  '-Wconversion',
  '-Wsign-conversion',
  '-Wshadow',
  '-Wstrict-prototypes',
  '-Wmissing-prototypes',
  '-Wwrite-strings',
  '-Wundef',
  '-Wdouble-promotion',
  '-Wformat=2',
  '-Wnull-dereference',
  '-Wcast-qual',
  '-Wextra-semi',
  '-Wpedantic',
  '-Wimplicit-fallthrough',
  '-Wcast-align',
  '-Wbad-function-cast',
  '-Wredundant-decls',
  '-Wstrict-overflow=1',
  '-Walloca',
  '-Wformat-signedness',
  '-Wthread-safety',
  '-Wconditional-uninitialized',
  '-Wloop-analysis',
  '-Wshift-overflow',
  '-Wcomma',
  '-Wassign-enum',
  '-Wunreachable-code-aggressive',
  '-Wfloat-equal',
  '-Wpointer-arith',
  '-Winit-self',
  '-Wnonnull',
  '-Wno-gcc-install-dir-libstdcxx',
])

add_project_arguments(warning_flags, language: 'c')

hardening_flags = cc.get_supported_arguments([
  '-fstack-protector-strong',
  '-fstack-clash-protection',
  '-fcf-protection=full',
  '-fPIE',
  '-ftrivial-auto-var-init=zero',
  '-fstrict-flex-arrays=3',
  '-fzero-call-used-regs=used',
  '-fno-plt',
  '-fno-strict-aliasing',
  '-fno-delete-null-pointer-checks',
])

# _FORTIFY_SOURCE is incompatible with msan: glibc's fortified wrappers
# (memcpy -> __memcpy_chk) execute in uninstrumented libc, so shadow does
# not propagate through any fortified copy — every harness drowns in false
# positives. chromium/llvm do the same: fortify is dropped for msan only.
if get_option('runtime_checks') != 'msan'
  hardening_flags += cc.get_supported_arguments([
    '-U_FORTIFY_SOURCE',
    '-D_FORTIFY_SOURCE=3',
  ])
endif

hardening_link_flags = cc.get_supported_link_arguments([
  '-pie',
  '-Wl,-z,relro',
  '-Wl,-z,now',
  '-Wl,-z,noexecstack',
  '-Wl,-z,separate-code',
  '-Wl,-z,defs',
  '-Wl,--as-needed',
])

runtime_checks = get_option('runtime_checks')
asan_active = (runtime_checks == 'asan' or runtime_checks == 'maximum') or get_option('b_sanitize') != 'none'
# msan/tsan also replace the allocator and conflict with scudo/cfi/lto
allocator_replaced = asan_active or runtime_checks == 'msan' or runtime_checks == 'tsan'
shadow_sanitizer = runtime_checks == 'msan' or runtime_checks == 'tsan'
# safestack and the sanitizer runtimes share sanitizer-common symbols and
# cannot be linked together, so any active runtime sanitizer displaces it
sanitizer_active = runtime_checks != 'none' or asan_active

if cc.get_id() == 'clang'
  # clang 15 gates auto-var-init behind an experimental opt-in.
  hardening_flags += cc.get_supported_arguments([
    '-enable-trivial-auto-var-init-zero-knowing-it-will-be-removed-from-clang',
  ])
  # clang-only exploit mitigations: CFI (forward-edge control-flow integrity,
  # requires LTO) and SafeStack (separate stack for unsafe objects, making
  # stack-smashing return-address overwrites impossible). Both measured
  # throughput-neutral on the terminal core benchmark. SafeStack is
  # incompatible with ASan (both own the stack frame layout), so it is
  # dropped when runtime_checks=asan — ASan's stack protection is a strict
  # superset in detection power.
  if not sanitizer_active
    hardening_flags += cc.get_supported_arguments([
      '-fsanitize=safe-stack',
    ])
    hardening_link_flags += cc.get_supported_link_arguments([
      '-fsanitize=safe-stack',
    ])
  endif
  # CFI requires LTO and explicit visibility in the same invocation, so probe them as a unit.
  cfi_args = ['-flto', '-fsanitize=cfi', '-fvisibility=hidden']
  # tsan is documented incompatible with cfi, and msan-instrumented lto
  # objects break the cfi lowering — the shadow flavors get neither
  if not shadow_sanitizer and cc.has_multi_arguments(cfi_args) and cc.has_multi_link_arguments(cfi_args)
    hardening_flags += cfi_args
    hardening_link_flags += cfi_args
  endif
  # scudo hardened allocator (the production allocator backing android):
  # quarantined frees, randomized placement and checksummed chunk headers
  # make heap exploitation materially harder for a few percent of cpu and
  # about a megabyte of memory. user policy: security wins over efficiency.
  # asan already replaces the allocator, so the sanitize build must skip it.
  # scudo + ubsan coexist fine (verified); only asan replaces the allocator.
  # safestack is the conflicting piece and is handled above.
  if not allocator_replaced
    scudo_args = ['-fsanitize=scudo']
    if cc.has_multi_link_arguments(scudo_args)
      hardening_link_flags += scudo_args
    endif
  endif
endif

# debug-grade runtime checking in the release build, per user policy
# (security/correctness over peak performance). asan catches use-after-free,
# out-of-bounds and use-after-return at runtime and aborts with a report
# instead of corrupting memory — turning exploit-primitive memory bugs into
# process death. ubsan is the cheaper tier (undefined behaviour only).
# -fno-sanitize-recover: a detected violation must kill the process, never
# continue in a corrupted state.
if runtime_checks != 'none' and get_option('b_sanitize') == 'none'
  if runtime_checks == 'maximum'
    # everything clang-23 can stack at once, including research-grade
    # instrumentation (per user policy: all sanitizers, even experimental
    # ones): address+undefined cover memory/ub, local-bounds tightens
    # array indexing on locals, implicit-conversion and unsigned-shift-base
    # catch value-corrupting arithmetic, nullability-enforcement is off
    # (requires source annotations), and -fsanitize=type is the llvm
    # typesanitizer — experimental type-based-alias-analysis violation
    # detection. intentional unsigned wraparound (hashing) uses unsigned
    # types which the integer set does not flag.
    # arch-tuned maximal memory checking: aarch64 gets hwasan — the
    # hardware-assisted sanitizer with materially lower memory cost and
    # near-identical detection coverage, which x86 cannot run — while x86
    # keeps classic asan. the shadow-memory families are mutually
    # exclusive, so this is the optimum per architecture, not a compromise.
    cpu = host_machine.cpu_family()
    # user decision: asan everywhere — its deterministic redzone detection
    # beats hwasan's probabilistic tags even at the higher memory cost
    mem_san = 'address'
    # NOTE: -fsanitize=type (typesan) is mutually exclusive with asan —
    # clang hard-errors on the combination, and because meson probes the
    # whole set at once, including it here silently discarded EVERY
    # sanitizer. asan is strictly more valuable than type-based aliasing
    # checks, so typesan is out; it can only ever be a separate ci flavor
    rc_args = cc.get_supported_arguments([
      '-fsanitize=' + mem_san + ',undefined,local-bounds,unsigned-shift-base,implicit-conversion',
      '-fno-sanitize-recover=all',
      '-fno-omit-frame-pointer',
    ])
    # aarch64 control-flow hardware: pointer authentication + branch target
    # identification, the arm counterpart of x86 cf-protection
    if cpu == 'aarch64'
      rc_args += cc.get_supported_arguments(['-mbranch-protection=standard'])
      hardening_link_flags += cc.get_supported_link_arguments(['-mbranch-protection=standard'])
    endif
  elif runtime_checks == 'asan'
    rc_args = cc.get_supported_arguments([
      '-fsanitize=address,undefined',
      '-fno-sanitize-recover=all',
      '-fno-omit-frame-pointer',
    ])
  elif runtime_checks == 'msan'
    # memorysanitizer: uninitialized-memory detection. mutually exclusive
    # with asan (shadow-memory conflict) and only meaningful when every
    # linked library is instrumented too — used for the core-only test
    # harnesses in ci, never for the gui binary. track-origins=2 records
    # the full allocation chain of the poisoned memory.
    # note: track-origins cannot go through get_supported_arguments —
    # clang warns 'unused' when it is probed without -fsanitize=memory in
    # the same invocation, so meson would silently drop it. it has been
    # valid since clang 3.x; require it.
    rc_args = cc.get_supported_arguments([
      '-fsanitize=memory',
      '-fno-sanitize-recover=all',
      '-fno-omit-frame-pointer',
    ])
    rc_args += ['-fsanitize-memory-track-origins=2']
  elif runtime_checks == 'tsan'
    # threadsanitizer: data-race detection. also mutually exclusive with
    # asan. pie is mandatory for tsan and already forced globally.
    rc_args = cc.get_supported_arguments([
      '-fsanitize=thread',
      '-fno-sanitize-recover=all',
      '-fno-omit-frame-pointer',
    ])
  else
    rc_args = cc.get_supported_arguments([
      '-fsanitize=undefined',
      '-fno-sanitize-recover=all',
      '-fno-omit-frame-pointer',
    ])
  endif
  rc_link = rc_args
  if cc.has_multi_arguments(rc_args) and cc.has_multi_link_arguments(rc_link)
    hardening_flags += rc_args
    hardening_link_flags += rc_link
  else
    # degrading silently would ship an unprotected binary while claiming
    # the hardening in documentation — the correct behavior is to fail
    error('runtime_checks=' + runtime_checks + ' requested but the compiler does not support the sanitizer set; use a newer clang or -Druntime_checks=none explicitly')
  endif
endif

# windows sdk feature probes: the same source must build against old and
# new SDK headers, so newer mitigation policy fields are compiled in only
# when the header actually has them (the policy itself is best-effort at
# runtime on older Windows).
if host_machine.system() == 'windows'
  windows_sdk_probes = [
    ['NIATEMU_WINDOWS_SDK_SPECTRE_ROP', '''#include <windows.h>
int main(void) {
  PROCESS_MITIGATION_SIDE_CHANNEL_ISOLATION_POLICY policy = {0};
  policy.EnableExportAddressFilter = 1;
  policy.EnableImportAddressFilter = 1;
  policy.EnableRopStackPivot = 1;
  return (int)policy.EnableRopCallerCheck;
}'''],
    ['NIATEMU_WINDOWS_SDK_ACTCTX_TRUST', '''#include <windows.h>
int main(void) {
  PROCESS_MITIGATION_POLICY policy = ProcessActivationContextTrustPolicy;
  return (int)policy;
}'''],
  ]
  foreach probe : windows_sdk_probes
    if cc.compiles(probe[1], name: probe[0])
      add_project_arguments('-D' + probe[0] + '=1', language: 'c')
    endif
  endforeach
endif

add_project_arguments(hardening_flags, language: 'c')
add_project_link_arguments(hardening_link_flags, language: 'c')

if cc.get_id() == 'gcc' and cc.version().version_compare('<12')
  warning('gcc older than 12 silently drops -ftrivial-auto-var-init=zero and degrades _FORTIFY_SOURCE=3; use gcc-12 or newer for full hardening')
endif

# GCC 12+ vectorizes the branch-heavy parser hot loop with runtime-alias-check
# vectorized variants that measure ~30% slower than scalar (-O2 scalar: 55MiB/s,
# vectorized: 39MiB/s on the terminal core benchmark). clang does not exhibit
# the regression. Disable tree vectorization only for the terminal core, where
# the workload is byte-serial escape parsing, and keep it elsewhere.
core_novec_flags = cc.get_supported_arguments([
  '-fno-tree-vectorize',
  '-fno-tree-slp-vectorize',
])

core_inc = include_directories('src')
utf8proc = dependency('libutf8proc', required: false)
# msan is only sound when every byte of linked code is instrumented — the
# system libutf8proc is not, and its writes look uninitialized to msan,
# flooding every harness with false positives. the vendored copy compiles
# in-tree, so for msan builds it replaces the system dependency entirely
# (same library, same api — just instrumented). platforms without a system
# libutf8proc (windows) use the vendored copy for the same reason: the
# terminal core must build everywhere, and the vendored source is pinned.
# xcb powers cross-window tab docking on x11 (window geometry hand-off via x
# properties). optional: the feature degrades to no-op without it.
xcb_dep = dependency('xcb', required: false)
if xcb_dep.found()
  add_project_arguments('-DNIATEMU_HAVE_XCB=1', language: 'c')
endif

if runtime_checks == 'msan' or not utf8proc.found()
  # third-party code does not compile under the project's maximal warning
  # set (-Wassign-enum etc) — keep it in its own library with the project
  # warnings relaxed but msan instrumentation intact (project arguments
  # still apply; only the enum-assign pedantry is unwarranted upstream)
  utf8proc_vendored = static_library('utf8proc-vendored',
    ['third_party/utf8proc/utf8proc.c'],
    # utf8proc's public header switches to dllimport on windows unless the
    # static build is announced; this copy is linked statically everywhere
    c_args: ['-Wno-assign-enum', '-Wno-conversion', '-Wno-sign-conversion', '-Wno-cast-qual',
             '-DUTF8PROC_STATIC'],
    include_directories: include_directories('third_party/utf8proc'),
    gnu_symbol_visibility: 'hidden',
    install: false,
  )
  utf8proc = declare_dependency(
    link_with: utf8proc_vendored,
    include_directories: include_directories('third_party/utf8proc'),
    compile_args: ['-DUTF8PROC_STATIC'],
  )
endif

termcore = static_library('termcore',
  [
    'src/core/grid.c',
    'src/core/input.c',
    'src/core/parser.c',
    'src/core/sixel.c',
    'src/core/terminal.c',
    'src/core/unicode.c',
  ],
  c_args: core_novec_flags,
  include_directories: core_inc,
  dependencies: utf8proc,
  gnu_symbol_visibility: 'hidden',
  install: false,
)

termcore_dep = declare_dependency(
  link_with: termcore,
  include_directories: core_inc,
  dependencies: utf8proc,
)

# pure-function subset of the core (encoders, width tables) — no terminal
# state machine, safe to link into the isolated ui binary alongside the shim
termcore_pure = static_library('termcore-pure',
  [
    'src/core/input.c',
    'src/core/unicode.c',
  ],
  c_args: core_novec_flags,
  include_directories: core_inc,
  dependencies: utf8proc,
  gnu_symbol_visibility: 'hidden',
  install: false,
)

termcore_pure_dep = declare_dependency(
  # link_whole, not link_with: every consumer needs every pure function
  # (key encoding, width tables), and archive member selection through the
  # LTO plugin proved unreliable on arm64 (undefined references to members
  # that exist in the archive). there is nothing to gain from lazy loading
  # two objects, so they are always linked.
  link_whole: termcore_pure,
  include_directories: core_inc,
  dependencies: utf8proc,
)

test_exe = executable('termcore-test',
  'tests/termcore_test.c',
  dependencies: termcore_dep,
)

test('termcore behavior', test_exe)
image_test = executable('image-test', 'tests/image_test.c', dependencies: termcore_dep)
sixel_test = executable('sixel-test', 'tests/sixel_test.c', dependencies: termcore_dep)
test('sixel decoder semantics', sixel_test)
test('image placement semantics', image_test)
progress_test = executable('progress-test', 'tests/progress_test.c', dependencies: termcore_dep)
test('progress reporting semantics', progress_test)

# memory-safe parser process: compiled with fil-c (invisicaps + concurrent
# gc — memory errors are structurally impossible inside). built as a custom
# target because meson's compiler model cannot represent a second toolchain
# for one object set. sources mirror the termcore library plus the parser
# main; flags match the proven manual build.
# toolchain search order: system /opt/fil install first, then the vendored
# tarball extracted by tools/build-deps.sh (ci and from-source builds)
filcc = find_program('/opt/fil/bin/filcc', required: false)
if not filcc.found()
  vendored = meson.project_source_root() / '.deps' / 'filc-toolchain' / 'build' / 'bin' / 'filcc'
  filcc = find_program(vendored, required: false)
endif
if filcc.found()
  iso_parser_inputs = [
    'src/isolation/parser_main.c',
    'src/isolation/iso_protocol.h',
    'src/core/parser.c', 'src/core/grid.c', 'src/core/terminal.c',
    'src/core/unicode.c', 'src/core/input.c', 'src/core/sixel.c',
    'third_party/utf8proc/utf8proc.c', 'third_party/utf8proc/utf8proc.h',
    'third_party/utf8proc/utf8proc_data.c',
    'src/core/core_internal.h', 'src/core/term.h', 'src/core/unicode.h', 'src/core/input.h',
    'src/core/sixel.h',
  ]
  iso_parser = custom_target('niatemu-parser',
    output: 'niatemu-parser',
    input: iso_parser_inputs,
    command: [filcc, '-O2', '-std=c17',
      '-I', meson.project_source_root() / 'src',
      '-I', meson.project_source_root() / 'third_party' / 'utf8proc',
      '-o', '@OUTPUT@', '@INPUT0@',
      '@INPUT2@', '@INPUT3@', '@INPUT4@', '@INPUT5@', '@INPUT6@', '@INPUT7@',
      '@INPUT8@',
      '-lm', '-lutil'],
    build_by_default: true,
    install: true,
    install_dir: get_option('libexecdir') / 'niatemu')
endif

transcript_exe = executable('term-transcript',
  'tools/transcript.c',
  dependencies: termcore_dep,
)

fuzz_core_exe = executable('fuzz-core',
  'tools/fuzz_core.c',
  dependencies: termcore_dep,
)

chunk_determinism_test = executable('chunk-determinism-test',
  'tools/chunk_determinism_test.c',
  dependencies: termcore_dep,
)
test('chunked input converges to identical state', chunk_determinism_test, timeout: 120)

protocol_combination_test = executable('protocol-combination-test',
  'tests/protocol_combination_test.c',
  dependencies: termcore_dep,
)
test('protocol combination lifecycle and security', protocol_combination_test, timeout: 60)

security_probe_exe = executable('security-probe',
  'tools/security_probe.c',
  dependencies: termcore_dep,
)
test('security reflection resistance',
  find_program('python3'),
  args: [meson.project_source_root() / 'tests/security_reflection_test.py', security_probe_exe.full_path()],
  timeout: 120,
)
test('response alphabet audit',
  find_program('python3'),
  args: [meson.project_source_root() / 'tests/response_alphabet_audit.py', meson.project_source_root()],
  timeout: 10,
)

edge_case_test = executable('edge-case-test',
  'tests/edge_case_test.c',
  dependencies: termcore_dep,
)
test('adversarial edge case sweep', edge_case_test, timeout: 60)

bench_core_exe = executable('bench-core',
  'tools/bench_core.c',
  dependencies: termcore_dep,
)

if host_machine.system() == 'windows'
  # the native windows platform layer starts with the ConPTY pseudo
  # terminal: spawning, resizing, reading, writing and teardown are
  # exercised on a real windows runner; ui integration follows.
  pty_windows_test = executable('pty-windows-test',
    'tests/pty_windows_test.c',
    'src/platform/pty_windows.c',
    include_directories: core_inc,
  )
  test('conpty pseudo terminal spawn read write resize and teardown', pty_windows_test, timeout: 120)
  mitigations_windows_test = executable('mitigations-windows-test',
    'tests/mitigations_windows_test.c',
    'src/platform/mitigations_windows.c',
    include_directories: core_inc,
  )
  test('process mitigation policies are effective', mitigations_windows_test, timeout: 60)
  appcontainer_windows_test = executable('appcontainer-windows-test',
    'tests/appcontainer_windows_test.c',
    'src/platform/appcontainer_windows.c',
    include_directories: core_inc,
    dependencies: cc.find_library('userenv', required: false),
  )
  test('appcontainer sandbox blocks user file access', appcontainer_windows_test, timeout: 120)
endif

sdl3 = dependency('sdl3', required: false)
fcft = dependency('fcft', version: '>=3.1.0', required: false)
pixman = dependency('pixman-1', required: false)

if sdl3.found() and fcft.found() and pixman.found()
  # the gui stack is the only consumer of dbus: without a display there is
  # no notification or session integration to build, and the portable
  # terminal core must configure on systems that have no dbus at all
  dbus_dep = dependency('dbus-1', required: true)
  threads_dep = dependency('threads')
m_dep = cc.find_library('m', required: false)
  util_lib = cc.find_library('util', required: false)
  niatemu_term_exe = executable('niatemu',
    'src/platform/main.c',
    'src/platform/app_scope.c',
    'src/platform/sdl_platform.c',
    'src/platform/pty_posix.c',
    'src/platform/pty_stream.c',
    'src/platform/control_server.c',
    'src/platform/drop_filter.c',
    'src/platform/font_broker.c',
    'src/platform/pty_hub.c',
    'src/platform/sandbox.c',
    'src/platform/session_broker.c',
  'src/platform/split_layout.c',
    'src/platform/ui_config.c',
    'src/platform/ui_strings.c',
    'src/platform/url_broker.c',
    'src/platform/image_child.c',
    'src/platform/workspace.c',
    'src/platform/x11_dock.c',
    'src/isolation/iso_client.c',
    'src/render/image_decode.c',
    'src/render/pixman_render.c',
    dependencies: [termcore_dep, sdl3, fcft, pixman, util_lib, threads_dep, m_dep, xcb_dep, dbus_dep],
    install: true,
  )
  render_smoke = executable('render-smoke',
    'tools/render_smoke.c',
    'src/render/pixman_render.c',
    dependencies: [termcore_dep, fcft, pixman, m_dep],
  )
  test('renderer observable output', render_smoke)
  ligature_test = executable('ligature-test',
    'tests/ligature_test.c',
    'src/render/pixman_render.c',
    dependencies: [termcore_dep, fcft, pixman, m_dep],
  )
  test('JetBrains Mono ligature shaping changes only ligature pixels', ligature_test)
  sandbox_violation = executable('sandbox-violation',
    'tools/sandbox_violation.c',
    'src/platform/sandbox.c',
    include_directories: core_inc,
  )
  test('sandbox blocks new filesystem access',
    find_program('tests/verify_sandbox.sh'),
    args: [sandbox_violation.full_path()],
  )

  ui_config_test = executable('ui-config-test',
    'tests/ui_config_test.c',
    'src/platform/ui_config.c',
    'src/platform/ui_strings.c',
    include_directories: core_inc,
  )
  test('UI config atomic parsing', ui_config_test)

  url_broker_test = executable('url-broker-test',
    'tests/url_broker_test.c',
    'src/platform/url_broker.c',
    include_directories: core_inc,
  )
  test('URL broker accepts only strict HTTP(S) URIs', url_broker_test)

  drop_filter_test = executable('drop-filter-test',
    'tests/drop_filter_test.c',
    'src/platform/drop_filter.c',
    include_directories: core_inc,
  )
  test('drop filter shell-escapes file paths', drop_filter_test)

  workspace_test = executable('workspace-test',
    'tests/workspace_test.c',
    'src/platform/workspace.c',
    include_directories: core_inc,
  )
  test('workspace session snapshot serialization', workspace_test)

  session_broker_test = executable('session-broker-test',
    'tests/session_broker_test.c',
    'src/platform/session_broker.c',
    'src/platform/pty_posix.c',
    include_directories: core_inc,
    dependencies: [util_lib],
  )
  test('session broker spawns PTY and transfers descriptor', session_broker_test)

  app_scope_test = executable('app-scope-test',
    'tests/app_scope_test.c',
    'src/platform/app_scope.c',
    include_directories: core_inc,
    dependencies: [dbus_dep],
  )
  test('application scope cgroup matching', app_scope_test)

  pty_hub_output_test = executable('pty-hub-output-test',
    'tests/pty_hub_output_test.c',
    'src/platform/pty_hub.c',
    'src/platform/pty_stream.c',
    'src/platform/pty_posix.c',
    include_directories: core_inc,
    dependencies: [dependency('threads')],
  )
  test('pty hub output queue integrity and non-blocking writes', pty_hub_output_test, timeout: 60)

  font_broker_test = executable('font-broker-test',
    'tests/font_broker_test.c',
    'src/platform/font_broker.c',
    'src/platform/sandbox.c',
    include_directories: core_inc,
    dependencies: [fcft],
  )
  test('font broker instantiates new faces after sandboxing', font_broker_test)

  # every fork+exec helper owner must reap its child on stop: these two
  # executables assert kill(pid, 0) returns ESRCH after stop (a zombie
  # would still answer), which is the regression shape of the defunct
  # children the ui used to strand per window
  image_child_test = executable('image-child-test',
    'tests/image_child_test.c',
    'src/platform/image_child.c',
    'src/render/image_decode.c',
    include_directories: core_inc,
    dependencies: [m_dep],
  )
  test('image decoder helper reaped on stop', image_child_test)

  iso_view_damage_test = executable('iso-view-damage-test',
    'tests/iso_view_damage_test.c',
    'src/isolation/iso_client.c',
    include_directories: core_inc,
  )
  test('iso view damage-range conversion', iso_view_damage_test)

  split_layout_test = executable('split-layout-test',
    'tests/split_layout_test.c',
    'src/platform/split_layout.c',
    include_directories: core_inc,
  )
  test('split layout tree geometry and contraction', split_layout_test)

  python3_prog = find_program('python3', required: false)
  xdotool_prog = find_program('xdotool', required: false)
  xsel_prog = find_program('xsel', required: false)
  scrot_prog = find_program('scrot', required: false)
  if python3_prog.found() and xdotool_prog.found() and xsel_prog.found() and scrot_prog.found()
    test('real GUI extended key encoding',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_key_encoding.py', niatemu_term_exe.full_path()],
      timeout: 30,
      is_parallel: false,
    )
    test('real GUI persistent scrollback history',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_history.py', niatemu_term_exe.full_path()],
      timeout: 10,
      is_parallel: false,
    )
    test('real GUI tab creation switching and close',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_tabs.py', niatemu_term_exe.full_path()],
      timeout: 30,
      is_parallel: false,
    )
    test('real GUI workspace session save and restore',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_session.py', niatemu_term_exe.full_path()],
      timeout: 20,
      is_parallel: false,
    )
    test('real GUI vi mode keyboard selection',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_vi.py', niatemu_term_exe.full_path()],
      timeout: 12,
      is_parallel: false,
    )
    test('real GUI color scheme query',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_color_scheme.py', niatemu_term_exe.full_path()],
      timeout: 8,
      is_parallel: false,
    )
    test('real GUI configurable keybindings',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_keybindings.py', niatemu_term_exe.full_path()],
      timeout: 10,
      is_parallel: false,
    )
    test('real GUI settings overlay',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_settings_overlay.py', niatemu_term_exe.full_path()],
      timeout: 15,
      is_parallel: false,
    )
    test('real GUI tab detach migration',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_tab_detach.py', niatemu_term_exe.full_path()],
      timeout: 30,
      is_parallel: false,
    )
    test('real GUI drag-drop tab merge',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_tab_drag_merge.py', niatemu_term_exe.full_path()],
      timeout: 40,
      is_parallel: false,
    )
    test('real GUI detach and remerge tab',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_tab_remerge.py', niatemu_term_exe.full_path()],
      timeout: 40,
      is_parallel: false,
    )
    test('real GUI tab merge into existing window',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_tab_merge.py', niatemu_term_exe.full_path()],
      timeout: 30,
      is_parallel: false,
    )
    test('real GUI desktop notification',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_desktop_notification.py', niatemu_term_exe.full_path()],
      timeout: 15,
      is_parallel: false,
    )
    test('real GUI quake toggle',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_quake_toggle.py', niatemu_term_exe.full_path()],
      timeout: 15,
      is_parallel: false,
    )
    test('real GUI hamburger menu',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_hamburger_menu.py', niatemu_term_exe.full_path()],
      timeout: 15,
      is_parallel: false,
    )
    test('real GUI unbound hamburger menu actions',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_menu_actions.py', niatemu_term_exe.full_path()],
      timeout: 25,
      is_parallel: false,
    )
    test('real GUI URL hints',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_url_hints.py', niatemu_term_exe.full_path()],
      timeout: 10,
      is_parallel: false,
    )
    test('real GUI plaintext url hints',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_url_hints_plaintext.py', niatemu_term_exe.full_path()],
      timeout: 15,
      is_parallel: false,
    )
    test('real GUI fullscreen toggle',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_fullscreen.py', niatemu_term_exe.full_path()],
      timeout: 10,
      is_parallel: false,
    )
    test('real GUI command output copy',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_command_output.py', niatemu_term_exe.full_path()],
      timeout: 10,
      is_parallel: false,
    )
    test('real GUI search navigation',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_search_navigation.py', niatemu_term_exe.full_path()],
      timeout: 12,
      is_parallel: false,
    )
    test('real GUI double click word selection',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_selection_clicks.py', niatemu_term_exe.full_path()],
      timeout: 10,
      is_parallel: false,
    )
    test('real GUI selection overlay has no residue',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_selection_overlay.py', niatemu_term_exe.full_path()],
      timeout: 15,
      is_parallel: false,
    )
    test('real GUI closing the window leaves no processes',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_process_cleanup.py', niatemu_term_exe.full_path()],
      timeout: 30,
      is_parallel: false,
    )
    test('real GUI padding edge clicks',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_edge_clicks.py', niatemu_term_exe.full_path()],
      timeout: 15,
      is_parallel: false,
    )
    test('real GUI remote control',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_remote_control.py', niatemu_term_exe.full_path()],
      timeout: 10,
      is_parallel: false,
    )
    test('real GUI workspace autosave',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_workspace_autosave.py', niatemu_term_exe.full_path()],
      timeout: 10,
      is_parallel: false,
    )
    test('real GUI opacity',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_opacity.py', niatemu_term_exe.full_path()],
      timeout: 8,
      is_parallel: false,
    )
    test('real GUI multiline paste confirmation',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_paste_confirm.py', niatemu_term_exe.full_path()],
      timeout: 10,
      is_parallel: false,
    )
    test('real GUI scrollback pager',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_scrollback_pager.py', niatemu_term_exe.full_path()],
      timeout: 10,
      is_parallel: false,
    )
    test('real GUI tab attention',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_tab_attention.py', niatemu_term_exe.full_path()],
      timeout: 10,
      is_parallel: false,
    )
    test('real GUI memory-efficient font zoom',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_font_zoom.py', niatemu_term_exe.full_path()],
      timeout: 30,
      is_parallel: false,
    )
    test('real GUI split panes',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_split_panes.py', niatemu_term_exe.full_path()],
      timeout: 30,
      is_parallel: false,
    )
    test('real GUI split workspace restore',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_split_workspace.py', niatemu_term_exe.full_path()],
      timeout: 30,
      is_parallel: false,
    )
    test('real GUI image protocol',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_image_protocol.py', niatemu_term_exe.full_path()],
      timeout: 30,
      is_parallel: false,
    )
    test('real GUI large chunked image',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_image_large.py', niatemu_term_exe.full_path()],
      timeout: 60,
      is_parallel: false,
    )
    test('real GUI multiple windows',
      python3_prog,
      args: [meson.project_source_root() / 'tests/gui_multi_window.py', niatemu_term_exe.full_path()],
      timeout: 30,
      is_parallel: false,
    )
  endif

  executable('bench-render',
    'tools/bench_render.c',
    'src/render/pixman_render.c',
    dependencies: [termcore_dep, fcft, pixman, m_dep],
  )
else
  message('GUI executable disabled: requires sdl3, fcft, and pixman-1')
endif

cbmc_prog = find_program('cbmc', required: false)
if cbmc_prog.found()
  test('CBMC UTF-8 semantics and mutant detection',
    find_program('verification/verify_cbmc.sh'),
    timeout: 120,
  )
endif

fs = import('fs')
java_prog = find_program('java', required: false)
if java_prog.found() and fs.is_file(meson.project_source_root() / '.deps/tla/tla2tools.jar')
  test('TLA+ stream ordering and mutant detection',
    find_program('verification/verify_tla.sh'),
    timeout: 120,
  )
endif

coqc_prog = find_program('coqc', required: false)
if coqc_prog.found()
  test('Coq UTF-8 decoder machine-checked proof',
    coqc_prog,
    args: [meson.project_source_root() / 'verification/coq/Utf8Decoder.v'],
    timeout: 120,
  )
endif

weston_prog = find_program('weston', required: false)
if weston_prog.found() and sdl3.found() and fcft.found() and pixman.found()
  wayland_env = environment()
  wayland_env.set('NIATEMU_TERM_BIN', niatemu_term_exe.full_path())
  test('Wayland runtime smoke',
    find_program('tests/verify_wayland.sh'),
    timeout: 30,
    env: wayland_env,
  )
endif
python3_prog = find_program('python3', required: false)
tmux_prog = find_program('tmux', required: false)
if python3_prog.found() and tmux_prog.found()
  test('tmux differential terminal behavior',
    python3_prog,
    args: [meson.project_source_root() / 'tests/differential_tmux.py', transcript_exe],
    timeout: 30,
  )
endif

framac_prog = find_program('frama-c', required: false)
test('Frama-C WP UTF-8 decoder contracts',
  find_program('sh'),
  args: [meson.project_source_root() / 'verification/framac/run_wp.sh'],
  timeout: 600,
)

# isolated build: identical ui sources, but the terminal state machine is
# replaced by the shim over the memory-safe parser process. input encoding
# and width tables link from the pure subset (they are stateless functions
# of the published mode replica — see iso_protocol.h). feature degradation
# until the protocol extensions land: scrollback view, selection copy,
# images/sixel, osc52, notifications, prompt marks.
if sdl3.found() and fcft.found() and pixman.found()
niatemu_iso_exe = executable('niatemu-iso',
  'src/platform/main.c',
  'src/platform/app_scope.c',
  'src/platform/sdl_platform.c',
  'src/platform/pty_posix.c',
  'src/platform/pty_stream.c',
  'src/platform/control_server.c',
  'src/platform/drop_filter.c',
  'src/platform/font_broker.c',
  'src/platform/pty_hub.c',
  'src/platform/sandbox.c',
  'src/platform/session_broker.c',
  'src/platform/split_layout.c',
  'src/platform/ui_config.c',
  'src/platform/ui_strings.c',
  'src/platform/url_broker.c',
  'src/platform/image_child.c',
  'src/platform/workspace.c',
  'src/platform/x11_dock.c',
  'src/isolation/iso_client.c',
  'src/isolation/iso_term_shim.c',
  'src/render/image_decode.c',
  'src/render/pixman_render.c',
  dependencies: [termcore_pure_dep, sdl3, fcft, pixman, util_lib, threads_dep, m_dep, xcb_dep, dbus_dep],
  c_args: hardening_flags + ['-DNIATEMU_ISOLATED=1'],
  link_args: hardening_link_flags,
  include_directories: core_inc,
  gnu_symbol_visibility: 'hidden',
  install: false,
)
endif
