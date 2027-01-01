# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.16)
set(COMPONENTS main bootloader esptool_py)
set(EXCLUDE_COMPONENTS coap)
set(PROJECT_VER "1.4.1-lx106.1")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp8266-node)
