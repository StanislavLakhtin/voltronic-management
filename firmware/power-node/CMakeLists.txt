cmake_minimum_required(VERSION 3.16)

# The parts every node shares: firmware/components/node.
set(EXTRA_COMPONENT_DIRS ../components)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Checked by every update: an image of another project is refused.
project(power_node)
