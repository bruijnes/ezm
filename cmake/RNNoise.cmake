# SPDX-License-Identifier: AGPL-3.0-or-later
# RNNoise (Xiph, BSD-3-Clause): neural noise suppression for speech, 48 kHz, 10 ms frames.
# Source and trained model are pinned (commit + SHA-256 of the model, as RNNoise's own
# download_model.sh checks); the model also from an unchanged copy on EZM's GitHub releases,
# for when media.xiph.org cannot be reached. Offline: -DFETCHCONTENT_SOURCE_DIR_RNNOISE=<checkout> and
# -DFETCHCONTENT_SOURCE_DIR_RNNOISE_MODEL=<extracted model archive>.
include(FetchContent)
set(EZM_RNNOISE_MODEL 0a8755f8e2d834eff6a54714ecc7d75f9932e845df35f8b59bc52a7cfe6e8b37)
FetchContent_Declare(rnnoise
    GIT_REPOSITORY https://github.com/xiph/rnnoise.git
    GIT_TAG 70f1d256acd4b34a572f999a05c87bf00b67730d)
FetchContent_Declare(rnnoise_model
    URL https://media.xiph.org/rnnoise/models/rnnoise_data-${EZM_RNNOISE_MODEL}.tar.gz
        https://github.com/bruijnes/ezm/releases/download/deps-rnnoise-model/rnnoise_data-${EZM_RNNOISE_MODEL}.tar.gz
    URL_HASH SHA256=${EZM_RNNOISE_MODEL})
FetchContent_MakeAvailable(rnnoise rnnoise_model)

add_library(ezm_rnnoise STATIC
    ${rnnoise_SOURCE_DIR}/src/denoise.c
    ${rnnoise_SOURCE_DIR}/src/rnn.c
    ${rnnoise_SOURCE_DIR}/src/pitch.c
    ${rnnoise_SOURCE_DIR}/src/kiss_fft.c
    ${rnnoise_SOURCE_DIR}/src/celt_lpc.c
    ${rnnoise_SOURCE_DIR}/src/nnet.c
    ${rnnoise_SOURCE_DIR}/src/nnet_default.c
    ${rnnoise_SOURCE_DIR}/src/parse_lpcnet_weights.c
    ${rnnoise_SOURCE_DIR}/src/rnnoise_tables.c
    ${rnnoise_model_SOURCE_DIR}/src/rnnoise_data.c)
# The model's rnnoise_data.h must win over any copy in the source tree.
target_include_directories(ezm_rnnoise PRIVATE ${rnnoise_model_SOURCE_DIR}/src ${rnnoise_SOURCE_DIR}/src)
target_include_directories(ezm_rnnoise PUBLIC ${rnnoise_SOURCE_DIR}/include)
target_compile_definitions(ezm_rnnoise PRIVATE DISABLE_DEBUG_FLOAT _USE_MATH_DEFINES)
target_compile_definitions(ezm_rnnoise PUBLIC RNNOISE_EXPORT=) # static: export nothing
set_target_properties(ezm_rnnoise PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(ezm_rnnoise PRIVATE /W0 /bigobj)
else()
    target_compile_options(ezm_rnnoise PRIVATE -w -O2)
endif()
