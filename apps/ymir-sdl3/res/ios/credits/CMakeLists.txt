# The license and the credits shown under Settings > About (src/ios/AboutView.swift), embedded into the app.
#
# credits.json lists what is credited; "text" is the name of a file with the license. The texts of what is in this
# repository are taken from there. licenses/ has the others: of the packages from vcpkg, and of the projects some code was
# adapted from. Add new dependencies and adapted code to credits.json.

get_filename_component(REPO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
set(VENDOR_DIR "${REPO_DIR}/vendor")
set(FONT_LICENSE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../licenses")
set(CREDITS_DIR "${CMAKE_CURRENT_BINARY_DIR}/files")
set(CREDITS_FILES "")

function(add_credits_file NAME SOURCE)
    configure_file("${SOURCE}" "${CREDITS_DIR}/${NAME}" COPYONLY)
    set(CREDITS_FILES ${CREDITS_FILES} "${CREDITS_DIR}/${NAME}" PARENT_SCOPE)
endfunction()

add_credits_file(credits.json credits.json)
add_credits_file(contributors.txt ../../embed/about/contributors.txt)

add_credits_file(licenses/GPL-3.0.txt "${REPO_DIR}/LICENSE")
add_credits_file(licenses/concurrentqueue.txt "${VENDOR_DIR}/concurrentqueue/concurrentqueue/LICENSE.md")
add_credits_file(licenses/discord-rpc.txt "${VENDOR_DIR}/discord-rpc/LICENSE")
add_credits_file(licenses/dr_libs.txt "${VENDOR_DIR}/dr_libs/LICENSE")
add_credits_file(licenses/fmt.txt "${VENDOR_DIR}/fmt/LICENSE")
add_credits_file(licenses/hidapi.txt "${VENDOR_DIR}/SDL3/SDL/src/hidapi/LICENSE-bsd.txt")
add_credits_file(licenses/imgui.txt "${VENDOR_DIR}/imgui/imgui/LICENSE.txt")
add_credits_file(licenses/libchdr.txt "${VENDOR_DIR}/libchdr/libchdr/LICENSE.txt")
add_credits_file(licenses/lz4.txt "${VENDOR_DIR}/lz4/lz4/lib/LICENSE")
add_credits_file(licenses/mio.txt "${VENDOR_DIR}/mio/LICENSE")
add_credits_file(licenses/sdl.txt "${VENDOR_DIR}/SDL3/SDL/LICENSE.txt")
add_credits_file(licenses/stb.txt "${VENDOR_DIR}/stb/stb/LICENSE")
add_credits_file(licenses/xxhash.txt "${VENDOR_DIR}/xxHash/xxHash/LICENSE")
add_credits_file(licenses/yuv2rgb.txt "${VENDOR_DIR}/SDL3/SDL/src/video/yuv2rgb/LICENSE")

# (the directory has the version of the SDK in its name)
file(GLOB LZMA_LICENSE "${VENDOR_DIR}/libchdr/libchdr/deps/lzma-*/LICENSE")
list(GET LZMA_LICENSE 0 LZMA_LICENSE)
add_credits_file(licenses/lzma.txt "${LZMA_LICENSE}")

add_credits_file(licenses/font-m-plus-u.txt "${FONT_LICENSE_DIR}/M_PLUS_U/OFL.txt")
add_credits_file(licenses/font-material-symbols.txt "${FONT_LICENSE_DIR}/MaterialSymbols/LICENSE.txt")
add_credits_file(licenses/font-spline-sans.txt "${FONT_LICENSE_DIR}/Spline_Sans/OFL.txt")
add_credits_file(licenses/font-spline-sans-mono.txt "${FONT_LICENSE_DIR}/Spline_Sans_Mono/OFL.txt")
add_credits_file(licenses/font-zen-dots.txt "${FONT_LICENSE_DIR}/Zen_Dots/OFL.txt")

file(GLOB OTHER_LICENSES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/licenses/*.txt")
foreach (SOURCE ${OTHER_LICENSES})
    get_filename_component(NAME "${SOURCE}" NAME)
    add_credits_file("licenses/${NAME}" "${SOURCE}")
endforeach ()

cmrc_add_resource_library(ymir-sdl3-credits
    ALIAS ymir-sdl3::credits
    NAMESPACE ymir_sdl3_credits
    WHENCE "${CREDITS_DIR}"
    ${CREDITS_FILES}
)
