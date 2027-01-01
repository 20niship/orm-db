# install した orm を別のプロジェクトから使えることを確認する (run.sh から呼ぶ)。
cmake_minimum_required(VERSION 3.30)
project(orm_consumer LANGUAGES CXX)

find_package(orm 0.1 REQUIRED)
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE orm::orm)
