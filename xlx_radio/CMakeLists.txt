# xlx_radio: an ESP32-S3 "radio" that stays linked to a D-STAR reflector module (default XLX080 B) and plays
# what it hears on an I2S D/A (MAX98357A or PCM5102A). Receive only. Shares the codec (mbelib-neo, main/ambe_codec.c),
# the reflector packets (dstar_pc/refl.c), the D-STAR framing (vradio/dstar.c) and Wi-Fi (main/wifi_net.c) with the
# rest of this repository.
cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(xlx_radio)
