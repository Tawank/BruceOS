cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

project(ip_cameras)

include(elf_loader)
project_elf(ip_cameras)
