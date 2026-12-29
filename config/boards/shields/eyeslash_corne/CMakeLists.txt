# Copyright (c) 2026 The ZMK Contributors
# SPDX-License-Identifier: MIT

if(CONFIG_CORNE_RGB)
  zephyr_library_include_directories(${CMAKE_SOURCE_DIR}/include)
  zephyr_library_sources(corne_rgb.c)
  # ZMK only builds the &rgb_ug behavior together with its own effect engine,
  # which corne_rgb.c replaces.
  zephyr_library_sources(${CMAKE_SOURCE_DIR}/src/behaviors/behavior_rgb_underglow.c)

  # The dongle has no LEDs: it only tracks settings and forwards layer changes.
  if(NOT CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    zephyr_library_sources(corne_rgb_effects.c)
  endif()
endif()
