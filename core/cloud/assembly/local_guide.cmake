# SPDX-License-Identifier: MIT
# Select an asset only for a generated headless policy that actually exposes
# the idle WeChat shortcut. No board names, fallback product or global flags.
function(xiaotai_target_local_guide target generated)
    set(config "${generated}/xiaotai_product_config.h")
    set(policy "${generated}/xiaotai_product_policy_gen.h")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${config}" "${policy}")
    file(STRINGS "${config}" headless REGEX "^#define XIAOTAI_PRODUCT_INTERACTION +\"headless-key\"$")
    file(STRINGS "${config}" wechat REGEX "^#define XIAOTAI_FEATURE_WECHAT +1$")
    file(STRINGS "${policy}" dial REGEX "\"idle\", *\"main\", *\"double\", *\"call_first_wechat\"")
    if(NOT headless OR NOT wechat OR NOT dial)
        return()
    endif()
    set(wav "${xt_guide_root}/product/assets/audio/prompts/wechat_auth_guide_8k.wav")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${wav}")
    file(READ "${wav}" data HEX)
    string(REGEX REPLACE "(..)" "0x\\1," data "${data}")
    set(dir "${CMAKE_CURRENT_BINARY_DIR}/${target}_prompts")
    file(GENERATE OUTPUT "${dir}/wechat_guide_data.h"
        CONTENT "static const unsigned char wechat_guide_data[] = {${data}};\n")
    target_include_directories(${target} PRIVATE "${dir}")
    target_compile_definitions(${target} PRIVATE XIAOTAI_LOCAL_WECHAT_GUIDE=1)
endfunction()
get_filename_component(xt_guide_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
