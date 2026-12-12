cmake_minimum_required(VERSION 3.16)
project(psp-usb-accessory C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra -Wno-unused-parameter)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)
pkg_check_modules(JPEG REQUIRED IMPORTED_TARGET libjpeg)

set(SOURCES
	src/main.cpp
	src/Session.cpp
	src/Accessory.cpp
	src/DmbAccessory.cpp
	src/OneSegAccessory.cpp
	src/GpsAccessory.cpp
	src/CameraAccessory.cpp
	src/Microphone.cpp
	src/Picture.cpp
	src/tdmb/TDmb.cpp
	src/oneseg/OneSeg.cpp
	src/aes/rijndael.c
)

add_executable(psp-usb-accessory ${SOURCES})
target_link_libraries(psp-usb-accessory PkgConfig::LIBUSB PkgConfig::JPEG)

# The same program linked to a fake libusb with a simulated PSP behind it.
enable_testing()
function(add_psp_test name definitions)
	add_executable(test-${name} ${SOURCES} tests/FakePsp.cpp)
	target_include_directories(test-${name} PRIVATE ${LIBUSB_INCLUDE_DIRS})
	target_link_libraries(test-${name} PkgConfig::JPEG)
	target_compile_definitions(test-${name} PRIVATE ${definitions})
	add_test(NAME ${name} COMMAND test-${name} -v ${ARGN})
endfunction()
add_psp_test(dmb FAKE_PSP_PID=0x039E)
add_psp_test(refused FAKE_PSP_REFUSES)
add_psp_test(1seg FAKE_PSP_PID=0x02CA --1seg-keys test-keys.bin)
add_psp_test(camera FAKE_PSP_PID=0x0282)
add_psp_test(gps FAKE_PSP_PID=0x0283 --gps -12.3,45.6)
add_psp_test(mic FAKE_PSP_PID=0x025B)
