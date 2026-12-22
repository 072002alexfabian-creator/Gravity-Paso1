cmake_minimum_required(VERSION 3.22)
project(Gravity VERSION 0.2.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(GRAVITY_BUILD_PLUGIN "Compilar el plugin VST3 (necesita JUCE)" ON)
option(GRAVITY_BUILD_TESTS  "Compilar la prueba del motor" ON)

# ---- motor (C++ puro, sin JUCE) ----------------------------------------
add_library(gravity_engine STATIC
    engine/analysis.cpp engine/separate.cpp engine/extract.cpp engine/render.cpp
    engine/synth.cpp engine/lowend.cpp engine/oneshot.cpp engine/fulltrack.cpp)
target_include_directories(gravity_engine PUBLIC engine)
find_package(Threads REQUIRED)
target_link_libraries(gravity_engine PUBLIC Threads::Threads)
if(MSVC)
    target_compile_options(gravity_engine PRIVATE /O2 /fp:precise /W3 /utf-8)
else()
    target_compile_options(gravity_engine PRIVATE -O2 -Wall -Wextra)
endif()

if(GRAVITY_BUILD_TESTS)
    add_executable(gravity_oneshot_test tests/oneshot_test.cpp)
    target_link_libraries(gravity_oneshot_test PRIVATE gravity_engine)
    add_executable(gravity_fulltrack_test tests/fulltrack_test.cpp)
    target_link_libraries(gravity_fulltrack_test PRIVATE gravity_engine)
endif()

# ---- plugin -------------------------------------------------------------
if(GRAVITY_BUILD_PLUGIN)
    include(FetchContent)
    set(GRAVITY_JUCE_TAG "8.0.8" CACHE STRING "Version (tag) de JUCE")
    FetchContent_Declare(juce
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG ${GRAVITY_JUCE_TAG}
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(juce)

    # Dos versiones del mismo codigo: FULL (con IA, ~330 MB por el modelo) y LITE (sin IA, pocos MB)
    option(GRAVITY_LITE "Version ligera: sin IA ni modelo" OFF)
    if(GRAVITY_LITE)
        set(_gv_name "Gravity Kick Lite")
        set(_gv_code Grv3)
    else()
        set(_gv_name "Gravity")   # el Full mantiene el nombre "Gravity": asi tambien compila con la copia vieja del workflow
        set(_gv_code Grv2)
    endif()

    juce_add_plugin(Gravity
        COMPANY_NAME "Gravity"
        PLUGIN_MANUFACTURER_CODE Grvt
        PLUGIN_CODE ${_gv_code}
        FORMATS VST3 Standalone
        PRODUCT_NAME "${_gv_name}"
        IS_SYNTH TRUE
        NEEDS_MIDI_INPUT TRUE
        NEEDS_MIDI_OUTPUT FALSE
        VST3_CATEGORIES Instrument Synth
        COPY_PLUGIN_AFTER_BUILD FALSE)

    target_sources(Gravity PRIVATE
        Source/Common.cpp Source/AudioAnalyzer.cpp Source/PluginProcessor.cpp Source/PluginEditor.cpp Source/AiDrums.cpp)

    # Fuentes graffiti: assets/fonts/TitanOne.ttf y LilitaOne.ttf (el CI las descarga)
    set(_fonts ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/TitanOne.ttf ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/LilitaOne.ttf)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/TitanOne.ttf AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/LilitaOne.ttf)
        juce_add_binary_data(GravityFonts SOURCES ${_fonts})
        target_link_libraries(Gravity PRIVATE GravityFonts)
        target_compile_definitions(Gravity PRIVATE GRAVITY_HAS_FONTS=1)
    else()
        message(STATUS "Gravity: sin fuentes en assets/fonts, se usara una tipografia del sistema")
        target_compile_definitions(Gravity PRIVATE GRAVITY_HAS_FONTS=0)
    endif()

    # ---- IA: ONNX Runtime (se descarga al configurar; si falla, se compila sin IA y la interfaz lo dice) ----
    if(GRAVITY_LITE)
        message(STATUS "Gravity: version LITE, sin IA ni modelo")
        target_compile_definitions(Gravity PRIVATE GRAVITY_HAS_AI=0 GRAVITY_LITE=1)
    else()
    set(GRAVITY_ORT_VER "1.20.1" CACHE STRING "Version de ONNX Runtime")
    set(_ort_root ${CMAKE_BINARY_DIR}/ort/onnxruntime-win-x64-${GRAVITY_ORT_VER})
    if(WIN32 AND NOT EXISTS ${_ort_root}/include/onnxruntime_c_api.h)
        set(_ort_zip ${CMAKE_BINARY_DIR}/ort.zip)
        set(_ort_code 1)
        foreach(_try RANGE 1 3)   # hasta 3 intentos: una descarga caida no deja el build sin IA por un fallo puntual
            file(DOWNLOAD
                https://github.com/microsoft/onnxruntime/releases/download/v${GRAVITY_ORT_VER}/onnxruntime-win-x64-${GRAVITY_ORT_VER}.zip
                ${_ort_zip} STATUS _ort_st TIMEOUT 240 TLS_VERIFY ON)
            list(GET _ort_st 0 _ort_code)
            if(_ort_code EQUAL 0)
                break()
            endif()
            message(STATUS "Gravity: intento ${_try} de descargar ONNX Runtime fallo (${_ort_st})")
        endforeach()
        if(_ort_code EQUAL 0)
            file(ARCHIVE_EXTRACT INPUT ${_ort_zip} DESTINATION ${CMAKE_BINARY_DIR}/ort)
        else()
            message(WARNING "Gravity: no se pudo descargar ONNX Runtime; este build sale SIN IA y el plugin lo indicara como tal")
        endif()
    endif()
    if(WIN32 AND EXISTS ${_ort_root}/include/onnxruntime_c_api.h AND EXISTS ${_ort_root}/lib/onnxruntime.dll)
        message(STATUS "Gravity: IA activada (ONNX Runtime ${GRAVITY_ORT_VER})")
        target_include_directories(Gravity PRIVATE ${_ort_root}/include)
        target_compile_definitions(Gravity PRIVATE GRAVITY_HAS_AI=1)
        add_custom_command(TARGET Gravity_VST3 POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_ort_root}/lib/onnxruntime.dll $<TARGET_FILE_DIR:Gravity_VST3>)
        if(EXISTS ${_ort_root}/lib/onnxruntime_providers_shared.dll)
            add_custom_command(TARGET Gravity_VST3 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_ort_root}/lib/onnxruntime_providers_shared.dll $<TARGET_FILE_DIR:Gravity_VST3>)
        endif()
    else()
        target_compile_definitions(Gravity PRIVATE GRAVITY_HAS_AI=0)
    endif()

    # ---- modelo local de IA (HT-Demucs drums, ONNX, MIT) ----
    # El plugin NUNCA descarga nada al usarse. Si el archivo esta en assets/models al compilar (el CI lo trae en ese momento),
    # se empaqueta dentro del bundle: Gravity.vst3/Contents/Resources/models. Si no, hay que copiarlo a mano a
    # %APPDATA%\Gravity\models y el plugin lo dice en el pie mientras tanto.
    set(_model ${CMAKE_CURRENT_SOURCE_DIR}/assets/models/htdemucs_ft_drums.onnx)
    if(WIN32 AND EXISTS ${_model})
        add_custom_command(TARGET Gravity_VST3 POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:Gravity_VST3>/../Resources/models"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_model} "$<TARGET_FILE_DIR:Gravity_VST3>/../Resources/models")
        message(STATUS "Gravity: modelo local incluido en el bundle VST3")
    else()
        message(STATUS "Gravity: sin assets/models/htdemucs_ft_drums.onnx; el plugin lo buscara en el disco del usuario")
    endif()
    endif()   # GRAVITY_LITE

    target_compile_definitions(Gravity PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_USE_MP3AUDIOFORMAT=1)
    target_link_libraries(Gravity PRIVATE
        gravity_engine
        juce::juce_audio_utils
        juce::juce_dsp
        juce::juce_audio_formats
        juce::juce_audio_processors
        juce::juce_gui_basics
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)
    if(MSVC)
        target_compile_options(Gravity PRIVATE /utf-8)
    endif()
endif()
