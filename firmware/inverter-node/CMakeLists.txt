cmake_minimum_required(VERSION 3.16)

# The parts every node shares: firmware/components/node.
set(EXTRA_COMPONENT_DIRS ../components)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# The name is checked by every update: it stays voltronic_node, so nodes in the
# field keep accepting this firmware.
project(voltronic_node)
