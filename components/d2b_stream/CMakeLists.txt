# SPDX-License-Identifier: BSL-1.0
idf_component_register(SRCS "protocol.cpp" "control_session.cpp" "pcm_session.cpp" "sse_exclusion.cpp" "transport_lifecycle.cpp" INCLUDE_DIRS "include")
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
