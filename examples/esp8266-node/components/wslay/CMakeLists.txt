# SPDX-License-Identifier: Apache-2.0
# Frame codec only. The upstream frame codec uses sizeof() for the two
# scratch arrays; 4096 bytes for one send alone exceeds our transport stack.
set(src "$ENV{OC8266_DEPS}/wslay/lib")
set(gen "${CMAKE_CURRENT_BINARY_DIR}/frame")
file(MAKE_DIRECTORY "${gen}")
foreach(file wslay_frame.c wslay_frame.h wslay_net.c wslay_net.h)
    file(READ "${src}/${file}" text)
    string(REPLACE "uint8_t temp[4096]" "uint8_t temp[512]" text "${text}")
    string(REPLACE "uint8_t ibuf[4096]" "uint8_t ibuf[512]" text "${text}")
    file(WRITE "${gen}/${file}" "${text}")
endforeach()
idf_component_register(SRCS "${gen}/wslay_frame.c" "${gen}/wslay_net.c"
    INCLUDE_DIRS "${src}/includes" REQUIRES lwip)
target_compile_definitions(${COMPONENT_LIB} PUBLIC WSLAY_VERSION="1.1.1" PRIVATE HAVE_ARPA_INET_H=1)
