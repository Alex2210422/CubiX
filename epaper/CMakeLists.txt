cmake_minimum_required(VERSION 3.16)

# Версия прошивки: в GitHub Actions передаётся через переменную окружения CUBE_VERSION
if(DEFINED ENV{CUBE_VERSION})
    set(PROJECT_VER "$ENV{CUBE_VERSION}")
else()
    set(PROJECT_VER "0.0.0-dev")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Имя проекта проверяется при обновлении по Wi-Fi: прошивка кубика сюда не встанет, и наоборот
project(cubix_paper)
