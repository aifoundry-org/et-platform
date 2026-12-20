# Copyright (c) 2025 Ainekko, Co.
# SPDX-License-Identifier: Apache-2.0

# Host-side CLI for DM_CMD_MAXION_CTL; stdlib-only Python, nothing to build.
install(
  PROGRAMS et-maxion
  DESTINATION ${CMAKE_INSTALL_BINDIR}
  COMPONENT tools)
