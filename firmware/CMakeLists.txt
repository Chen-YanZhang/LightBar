# LightBar firmware - ESP-IDF project (ESP32-C6, 4 MB flash, Matter over Wi-Fi)
# App code lives in main/; reusable drivers/maths in components/.
# Build: idf.py set-target esp32c6 && idf.py build (product: build/lightbar.bin).
# Hardware limits of PCB3_3 and code compromises: docs/HARDWARE_COMPAT.md.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(lightbar)
