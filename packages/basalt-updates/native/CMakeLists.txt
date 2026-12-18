# JavaScript updates, contributed to whichever host is being built.
#
# Portable throughout: the staging is std::filesystem over core's verifier
# (native/core/UpdateManifest), and the module answers on every desktop --
# where updates can't run, with why. So there are no per-host sources, and the
# same tests run in all three suites.

set(BASALT_UPDATES_DIR ${CMAKE_CURRENT_LIST_DIR})

set_property(GLOBAL APPEND PROPERTY BASALT_PACKAGE_CORE_SOURCES
  ${BASALT_UPDATES_DIR}/UpdatesModule.cpp
  ${BASALT_UPDATES_DIR}/Staging.cpp)
set_property(GLOBAL APPEND PROPERTY BASALT_PACKAGE_INCLUDES ${BASALT_UPDATES_DIR})
set_property(GLOBAL APPEND PROPERTY BASALT_PACKAGE_TURBO_MODULES makeUpdatesTurboModule)
set_property(GLOBAL APPEND PROPERTY BASALT_PACKAGE_TESTS
  ${BASALT_UPDATES_DIR}/tests/test_staging.cpp)
