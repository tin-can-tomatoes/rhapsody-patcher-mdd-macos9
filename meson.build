# Builds the Mac OS 9 (PowerPC) app "Rhapsody MDD Patcher" with Retro68:
#   C sources --gcc--> XCOFF --MakePEF--> PEF --Rez--> MacBinary application
#
#   meson setup build --cross-file cross/retro68-ppc.ini
#   meson compile -C build
#
# The patch logic comes from rhapsody-patcher-common, kept in common/ (a git
# submodule) and reached by Meson through the symbolic link
# subprojects/common -> ../common. Apple's original BootX header is not built in
# unless asked for with -Dcommon:bootx_source=<image or device> or BOOTX_SOURCE
# (see common/README.md); an app built that way must not be published.
project('rhapsody-patcher-mdd-macos9', 'c',
  version : '0.8',
  meson_version : '>= 1.1.0',
  default_options : [
    'buildtype=plain',
    'optimization=2',
    'debug=false',
    'warning_level=1',     # -Wall
  ],
)

if not meson.is_cross_build()
  error('This project only builds with the Retro68 cross file: ' +
        'meson setup build --cross-file cross/retro68-ppc.ini')
endif
if not import('fs').is_file('common/meson.build')
  error('common/ is empty: run "git submodule update --init" first.')
endif

add_project_arguments('-Wno-pointer-sign', language : 'c')

makepef = find_program('makepef')
rez = find_program('rez')
rincludes = meson.get_external_property('rincludes')

common = subproject('common')
patchcore_dep = common.get_variable('patchcore_dep')

# The disk work runs in a Thread Manager thread: ThreadsLib (part of Mac OS since
# 7.5) is imported besides InterfaceLib.
xcoff = executable('RhapPatcher', 'src/mac_main.c',
  dependencies : patchcore_dep,
  link_args : ['-lThreadsLib'],
  name_suffix : 'xcoff',
)

pef = custom_target('RhapPatcher.pef',
  input : xcoff,
  output : 'RhapPatcher.pef',
  command : [makepef, '@INPUT@', '-o', '@OUTPUT@'],
)

custom_target('RhapPatcher.bin',
  input : [files('src/app.r'), pef],
  output : 'RhapPatcher.bin',
  command : [rez, '@INPUT0@', '-I' + rincludes,
             '-DCFRAG_NAME="Rhapsody MDD Patcher"',
             '-o', '@OUTPUT@', '-t', 'APPL', '-c', 'RhMD',
             '--data', '@INPUT1@'],
  build_by_default : true,
)
