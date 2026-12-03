# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Lei Zhou

cmake_minimum_required(VERSION 3.28)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(chassis_vecu LANGUAGES C)

# Zephyr's headers are system headers: the coding standard's warnings apply
# to this application's own code only.
get_property(zephyr_dirs TARGET zephyr_interface PROPERTY INTERFACE_INCLUDE_DIRECTORIES)
set_property(TARGET zephyr_interface APPEND PROPERTY
  INTERFACE_SYSTEM_INCLUDE_DIRECTORIES ${zephyr_dirs})

target_sources(app PRIVATE src/main.c src/scenario.c src/frames.c)
target_compile_options(app PRIVATE
  -Wall -Wextra -Werror -Wconversion -Wsign-conversion -Wshadow
  -Wcast-qual -Wdouble-promotion -Wstrict-prototypes -Wmissing-prototypes
  -Wformat=2 -Wundef
  # part of -Wall, switched off by Zephyr
  -Wunused-but-set-variable -Wpointer-sign -Wformat-zero-length)
# Per source file, so that it comes after Zephyr's own -std option.
set_source_files_properties(src/main.c src/scenario.c src/frames.c
  PROPERTIES COMPILE_OPTIONS -std=c11)
