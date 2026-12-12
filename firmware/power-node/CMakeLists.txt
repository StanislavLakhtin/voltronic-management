cmake_minimum_required(VERSION 3.16)

# The parts every node shares: firmware/components/node.
set(EXTRA_COMPONENT_DIRS ../components)

# 1.0.0+80132de: the number in firmware/VERSION and the commit.
include(${CMAKE_CURRENT_LIST_DIR}/../version.cmake)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Checked by every update: an image of another project is refused.
project(power_node)
