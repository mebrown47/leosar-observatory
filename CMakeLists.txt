cmake_minimum_required(VERSION 3.16)
project(leosar-rx VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_FLAGS_RELEASE "-O2")
option(NATIVE "Optimise for this CPU (-march=native)" ON)
if(NATIVE)
	add_compile_options(-march=native)
endif()
add_compile_options(-Wall -Wextra -Wno-unused-parameter)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(FFTW3F REQUIRED fftw3f)
pkg_check_modules(LIBAIRSPY libairspy)
pkg_check_modules(LIBHACKRF libhackrf)

add_library(leosar STATIC src/dsp.c src/fgb.c src/mids.c src/pds.c src/leo_demod.c)
target_include_directories(leosar PUBLIC src ${FFTW3F_INCLUDE_DIRS})
target_link_directories(leosar PUBLIC ${FFTW3F_LIBRARY_DIRS})
target_link_libraries(leosar PUBLIC ${FFTW3F_LIBRARIES} m Threads::Threads)

add_executable(leosar-rx src/main.c src/out.c src/input_file.c src/input_live.c)
target_link_libraries(leosar-rx leosar Threads::Threads)

add_custom_target(version_h
	COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR} -DOUT=${CMAKE_BINARY_DIR}/version.h
	        -DFALLBACK=${PROJECT_VERSION} -P ${CMAKE_SOURCE_DIR}/cmake/version.cmake
	BYPRODUCTS ${CMAKE_BINARY_DIR}/version.h)
add_dependencies(leosar-rx version_h)
target_include_directories(leosar-rx PRIVATE ${CMAKE_BINARY_DIR})

add_executable(test_leosar tests/test_leosar.c)
target_link_libraries(test_leosar leosar)

foreach(lib AIRSPY HACKRF)
	if(LIB${lib}_FOUND)
		target_compile_definitions(leosar-rx PRIVATE HAVE_${lib})
		target_include_directories(leosar-rx PRIVATE ${LIB${lib}_INCLUDE_DIRS})
		target_link_directories(leosar-rx PRIVATE ${LIB${lib}_LIBRARY_DIRS})
		target_link_libraries(leosar-rx ${LIB${lib}_LIBRARIES})
		message(STATUS "lib${lib} found: live input on")
	endif()
endforeach()

file(GLOB DEC406_SRC third_party/dec406/src/*.c)
add_executable(dec406_hex ${DEC406_SRC})
target_include_directories(dec406_hex PRIVATE third_party/dec406/include)
target_compile_options(dec406_hex PRIVATE -w)
target_link_libraries(dec406_hex m)

install(TARGETS leosar-rx dec406_hex RUNTIME DESTINATION bin)
