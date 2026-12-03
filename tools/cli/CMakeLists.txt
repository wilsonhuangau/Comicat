cmake_minimum_required(VERSION 3.10)
project(yomi_cli CXX)
set(CMAKE_CXX_STANDARD 17)
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)

find_package(CURL REQUIRED)
find_package(LibXml2 REQUIRED)
find_package(Threads REQUIRED)

# The Rust core: build it first with `cargo build --release` in rust/.
set(RUST_LIB ${ROOT}/rust/target/release/libyomi_core.a)
add_executable(yomi_cli main.cpp ${ROOT}/src/host/host.cpp)
target_include_directories(yomi_cli PRIVATE ${ROOT}/src ${ROOT}/rust/include)
target_link_libraries(yomi_cli PRIVATE ${RUST_LIB} CURL::libcurl LibXml2::LibXml2 Threads::Threads)
target_compile_options(yomi_cli PRIVATE -Wall -Wno-unused-parameter)
