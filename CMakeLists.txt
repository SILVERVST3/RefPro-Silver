cmake_minimum_required(VERSION 3.22)

# Runtime estático no Windows: o .vst3 não depende de instalar o VC++ Redistributable
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(RefProSilver VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 8.0.6
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(RefProSilver
    COMPANY_NAME "Silver"
    PLUGIN_MANUFACTURER_CODE Slvr
    PLUGIN_CODE Rfps
    FORMATS VST3 Standalone
    PRODUCT_NAME "RefPro SILVER"
    VST3_CATEGORIES Fx Analyzer
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
)

target_sources(RefProSilver PRIVATE
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp
    Source/LoopbackCapture.cpp
    Source/Demucs.cpp
)

target_compile_definitions(RefProSilver PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_USE_MP3AUDIOFORMAT=1
    JUCE_REPORT_APP_USAGE=0
)

target_link_libraries(RefProSilver
    PRIVATE
        juce::juce_audio_utils
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
)

# ---------------------------------------------------------------------------
# Vocal Balance por IA: HTDemucs (Meta, MIT) no ONNX Runtime (Microsoft, MIT)
#  - REFPRO_ORT_DIR       : pacote NuGet Microsoft.ML.OnnxRuntime já extraído (senão é baixado)
#  - REFPRO_DEMUCS_MODEL  : htdemucs_3s.onnx gerado por tools/export_demucs_onnx.py
# O runtime é carregado em tempo de execução (refpro_onnxruntime.dll ao lado do plugin): sem ele ou sem
# o modelo, o plugin funciona normalmente com o detector de voz heurístico.
option(REFPRO_VOCAL_AI "Build the AI vocal detection (ONNX Runtime + HTDemucs)" ON)
set(REFPRO_ORT_VERSION "1.32.0")
set(REFPRO_ORT_SHA256 "A9150BC2992CBBB6722070DA9910E1FFA989A8BFC67BDD5BB8E745CA755641DB")
set(REFPRO_ORT_DIR "" CACHE PATH "Extracted Microsoft.ML.OnnxRuntime NuGet package")
set(REFPRO_DEMUCS_MODEL "" CACHE FILEPATH "htdemucs_3s.onnx (tools/export_demucs_onnx.py)")

if(REFPRO_VOCAL_AI AND WIN32)
    file(TO_CMAKE_PATH "${REFPRO_ORT_DIR}" REFPRO_ORT_DIR)
    if(NOT REFPRO_ORT_DIR)
        set(REFPRO_ORT_DIR "${CMAKE_BINARY_DIR}/onnxruntime-${REFPRO_ORT_VERSION}")
        if(NOT EXISTS "${REFPRO_ORT_DIR}/build/native/include/onnxruntime_c_api.h")
            set(_nupkg "${CMAKE_BINARY_DIR}/onnxruntime-${REFPRO_ORT_VERSION}.nupkg")
            message(STATUS "Downloading ONNX Runtime ${REFPRO_ORT_VERSION} (NuGet)")
            file(DOWNLOAD "https://www.nuget.org/api/v2/package/Microsoft.ML.OnnxRuntime/${REFPRO_ORT_VERSION}"
                 "${_nupkg}" EXPECTED_HASH SHA256=${REFPRO_ORT_SHA256} SHOW_PROGRESS)
            file(ARCHIVE_EXTRACT INPUT "${_nupkg}" DESTINATION "${REFPRO_ORT_DIR}"
                 PATTERNS "build/native/include/*" "runtimes/win-x64/native/onnxruntime.dll" "LICENSE" "ThirdPartyNotices.txt")
        endif()
    endif()

    set(_ort_dll "${REFPRO_ORT_DIR}/runtimes/win-x64/native/onnxruntime.dll")
    if(EXISTS "${REFPRO_ORT_DIR}/build/native/include/onnxruntime_c_api.h" AND EXISTS "${_ort_dll}")
        target_include_directories(RefProSilver PRIVATE "${REFPRO_ORT_DIR}/build/native/include")
        target_compile_definitions(RefProSilver PUBLIC REFPRO_HAS_ORT=1)

        set(_notices "${CMAKE_CURRENT_SOURCE_DIR}/licenses/Demucs-LICENSE.txt"
                     "${CMAKE_CURRENT_SOURCE_DIR}/licenses/OnnxRuntime-LICENSE.txt")
        if(EXISTS "${REFPRO_ORT_DIR}/ThirdPartyNotices.txt")
            list(APPEND _notices "${REFPRO_ORT_DIR}/ThirdPartyNotices.txt")
        endif()

        file(TO_CMAKE_PATH "${REFPRO_DEMUCS_MODEL}" _model)
        if(_model AND NOT IS_ABSOLUTE "${_model}")
            get_filename_component(_model "${_model}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        endif()
        if(_model AND EXISTS "${_model}")
            message(STATUS "Vocal AI model: ${_model}")
        else()
            message(WARNING "REFPRO_DEMUCS_MODEL not set: the build has no htdemucs_3s.onnx (vocal AI falls back to the heuristic)")
            set(_model "")
        endif()

        # VST3: DLL ao lado do binário (Contents/x86_64-win), modelo e licenças em Contents/Resources
        if(TARGET RefProSilver_VST3)
            set(_vst3_bin "$<TARGET_FILE_DIR:RefProSilver_VST3>")
            add_custom_command(TARGET RefProSilver_VST3 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_ort_dll}" "${_vst3_bin}/refpro_onnxruntime.dll"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${_vst3_bin}/../Resources/licenses"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_notices} "${_vst3_bin}/../Resources/licenses"
                VERBATIM)
            if(_model)
                add_custom_command(TARGET RefProSilver_VST3 POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_model}" "${_vst3_bin}/../Resources/htdemucs_3s.onnx"
                    VERBATIM)
            endif()
        endif()

        # App: tudo ao lado do .exe
        if(TARGET RefProSilver_Standalone)
            set(_app_bin "$<TARGET_FILE_DIR:RefProSilver_Standalone>")
            add_custom_command(TARGET RefProSilver_Standalone POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_ort_dll}" "${_app_bin}/refpro_onnxruntime.dll"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${_app_bin}/licenses"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_notices} "${_app_bin}/licenses"
                VERBATIM)
            if(_model)
                add_custom_command(TARGET RefProSilver_Standalone POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_model}" "${_app_bin}/htdemucs_3s.onnx"
                    VERBATIM)
            endif()
        endif()
    else()
        message(WARNING "ONNX Runtime not found in ${REFPRO_ORT_DIR}: building without AI vocal detection")
    endif()
endif()
