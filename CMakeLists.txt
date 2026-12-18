cmake_minimum_required(VERSION 3.22)
project(lumen LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# native_app_glue идёт в составе Android NDK
set(APP_GLUE ${ANDROID_NDK}/sources/android/native_app_glue)
add_library(app_glue STATIC ${APP_GLUE}/android_native_app_glue.c)
target_include_directories(app_glue PUBLIC ${APP_GLUE})

# engine.cpp подключается из main.cpp (#include), отдельно его собирать не нужно
add_library(lumen SHARED main.cpp)
target_compile_options(lumen PRIVATE -O2 -Wall)
target_link_libraries(lumen app_glue GLESv3 EGL log android)
set_target_properties(lumen PROPERTIES LINK_FLAGS "-u ANativeActivity_onCreate")
