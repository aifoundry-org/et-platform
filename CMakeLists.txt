cmake_minimum_required(VERSION 3.5)
project(etsys)

#
# Allow projects to find cmake directory in source and installed paths
#
list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)
list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake-modules)
list(APPEND CMAKE_MODULE_PATH ${CMAKE_INSTALL_PREFIX}/lib/cmake)

configure_file(cmake/riscv64-ec-toolchain.cmake.in ${CMAKE_INSTALL_PREFIX}/lib/cmake/riscv64-ec-toolchain.cmake @ONLY)

set(ET_PLATFORM_PATH ${CMAKE_INSTALL_PREFIX})
include(ProjectFunctions)

#
# Install CMake files useful for compiling subprojects.
#
file(COPY cmake/ProjectFunctions.cmake DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/cmake/aifoundry-utils)
file(COPY cmake/Findlibcap.cmake DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/cmake)
file(COPY cmake/Findgflags.cmake DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/cmake)
file(COPY cmake-modules DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/cmake)

# External dependencies
# g3log v1.1-408-g38dbddc
ThirdParty(g3log https://github.com/KjellKod/g3log 38dbddc7071666ef6cc02f24ff30a8773ee4222f "-DUSE_DYNAMIC_LOGGING_LEVELS=ON -DADD_G3LOG_UNIT_TEST=OFF -DINSTALL_G3LOG=ON")
# easy_profiler v2.1.0-66-gcc0e154
ThirdParty(easy_profiler https://github.com/yse/easy_profiler.git cc0e154635e5433344c4fb4fe940939a05465701 "-DEASY_PROFILER_NO_GUI=ON")
ThirdParty(cereal https://github.com/USCiLab/cereal.git v1.3.2 "-DJUST_INSTALL_CEREAL=ON")

#
# Install the public headers of the linux driver.
#
HostProject(et-driver "")

#
# Common Software
#
HostProject(common-sw "" g3log)
HostProject(device-api "" common-sw)
DeviceProject(etsoc-hal "")
HostProject(erbium-hal "")
DeviceProject(et-trace "")
DeviceProject(et-common-libs "-DENABLE_WARNINGS_AS_ERRORS=OFF" et-trace etsoc-hal erbium-hal)

#
# Firmware
#
HostProject(tf-protocol "")
HostProject(firmware-flash-tool "")
DeviceProject(signedImageFormat "")

DeviceProject(device-bootloaders
	"-DBUILD_DOC=OFF -DENABLE_WARNINGS_AS_ERRORS=OFF"
	signedImageFormat device-api firmware-flash-tool
	tf-protocol etsoc-hal et-trace et-common-libs
)

DeviceProject(device-minion-runtime
	"-DENABLE_CMD_EXECUTION_TRACE=OFF"
	device-api signedImageFormat et-trace
	etsoc-hal et-common-libs
	et-common-libs
)

#
# Compute kernels
#
DeviceProject(dnn-library "-DENABLE_WARNINGS_AS_ERRORS=OFF"
       et-common-libs et-trace
)

#
# Test kernels
#
DeviceProject(test-compute-kernels ""
	et-common-libs et-trace
)

#
# Runtime
#
HostProject(sw-sysemu "" g3log common-sw et-driver erbium-hal)
HostProject(devicelayer  "" common-sw sw-sysemu)
HostProject(esperanto-tools-libs ""
            devicelayer device-api g3log cereal easy_profiler
	    device-bootloaders device-minion-runtime
)

#
# GP-SDK
#
set(PROJECT_BASE_DIR "gp-sdk")
HostProject(host "-DET_SDK_HOME=${ET_PLATFORM_PATH}" device-api devicelayer esperanto-tools-libs dnn-library common-sw sw-sysemu)
DeviceProject(device "-DET_SDK_HOME=${ET_PLATFORM_PATH} -DADDRESS:STRING=0x8006335000" dnn-library et-common-libs)
set(PROJECT_BASE_DIR ".")

HostProject(dnn-library-api "-DENABLE_WARNINGS_AS_ERRORS=OFF"
       dnn-library
)

#
# Device Management and Control
#
HostProject(devicemanagement "" device-api common-sw devicelayer device-bootloaders)
HostProject(device-management-application "" common-sw g3log devicelayer devicemanagement et-trace)
