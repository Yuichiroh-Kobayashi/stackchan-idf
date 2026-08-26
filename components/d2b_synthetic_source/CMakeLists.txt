# SPDX-License-Identifier: BSL-1.0
idf_component_register(SRCS "synthetic_source.cpp" INCLUDE_DIRS "include" REQUIRES d2b_stream)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
