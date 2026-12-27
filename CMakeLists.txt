cmake_minimum_required(VERSION 3.21)
project(QuirewiseEbook VERSION 0.9.0 LANGUAGES C)

option(QUIREWISE_BUILD_SHARED "Build Quirewise libraries as shared libraries" OFF)

if(QUIREWISE_BUILD_SHARED)
    set(QW_LIBRARY_TYPE SHARED)
else()
    set(QW_LIBRARY_TYPE STATIC)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(CTest)

if(NOT TARGET Quirewise::Types)
    if(QUIREWISE_TYPES_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_TYPES_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/quirewise-types")
    else()
        find_package(QuirewiseTypes CONFIG REQUIRED)
    endif()
endif()
if(NOT TARGET Quirewise::Deflate)
    if(QUIREWISE_DEFLATE_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_DEFLATE_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/quirewise-deflate")
    else()
        find_package(QuirewiseDeflate CONFIG REQUIRED)
    endif()
endif()
if(NOT TARGET Quirewise::Crypto)
    if(QUIREWISE_CRYPTO_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_CRYPTO_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/quirewise-crypto")
    else()
        find_package(QuirewiseCrypto CONFIG REQUIRED)
    endif()
endif()
if(NOT TARGET Quirewise::Charset)
    if(QUIREWISE_CHARSET_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_CHARSET_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/quirewise-charset")
    else()
        find_package(QuirewiseCharset CONFIG REQUIRED)
    endif()
endif()
if(NOT TARGET Quirewise::Archive)
    if(QUIREWISE_ARCHIVE_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_ARCHIVE_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/quirewise-archive")
    else()
        find_package(QuirewiseArchive CONFIG REQUIRED)
    endif()
endif()
if(NOT TARGET Quirewise::Data)
    if(QUIREWISE_DATA_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_DATA_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/quirewise-data")
    else()
        find_package(QuirewiseData CONFIG REQUIRED)
    endif()
endif()
if(NOT TARGET Quirewise::Txt)
    if(QUIREWISE_TXT_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_TXT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/quirewise-txt")
    else()
        find_package(QuirewiseTxt CONFIG REQUIRED)
    endif()
endif()

if(NOT TARGET Quirewise::Core)
    if(QUIREWISE_CORE_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_CORE_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/quirewise-core")
    else()
        find_package(QuirewiseCore CONFIG REQUIRED)
    endif()
endif()

file(GLOB QW_EBOOK_EXTRAS_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/v03/ebook/src/formats/mdict/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/v03/ebook/src/formats/text/*.c")

add_library(quirewise_ebook ${QW_LIBRARY_TYPE}
    src/epub.c
    src/epub_text_util.c
    src/epub_write.c
    src/fb2.c
    src/mobi.c
    src/mobi_write.c
    src/ebook_family.c
    src/ebook_extras_provider.c
    src/ebook_extras_reader.c
    ${QW_EBOOK_EXTRAS_SOURCES})
add_library(Quirewise::Ebook ALIAS quirewise_ebook)
set_target_properties(quirewise_ebook PROPERTIES
    EXPORT_NAME Ebook
    POSITION_INDEPENDENT_CODE ON
    C_STANDARD 11
    C_STANDARD_REQUIRED ON)
target_compile_features(quirewise_ebook PUBLIC c_std_11)
target_include_directories(quirewise_ebook
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/v03/ebook/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/v03/ebook/src/core"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/v03/ebook/src/formats/mdict"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/v03/ebook/src/formats/text")
target_link_libraries(quirewise_ebook
    PUBLIC Quirewise::Core Quirewise::Types Quirewise::Deflate Quirewise::Crypto Quirewise::Charset
    PRIVATE Quirewise::Archive Quirewise::Data Quirewise::Txt)
if(QUIREWISE_BUILD_SHARED AND UNIX)
    # Make indirect ELF dependencies discoverable in separate prefixes.
    target_link_libraries(quirewise_ebook INTERFACE
        $<INSTALL_INTERFACE:$<LINK_ONLY:Quirewise::Archive>>
        $<INSTALL_INTERFACE:$<LINK_ONLY:Quirewise::Data>>
        $<INSTALL_INTERFACE:$<LINK_ONLY:Quirewise::Txt>>)
endif()

if(MSVC)
    target_compile_options(quirewise_ebook PRIVATE /W4)
else()
    target_compile_options(quirewise_ebook PRIVATE -Wall -Wextra -Wpedantic
        -Wshadow -Wstrict-prototypes -Wmissing-prototypes)
endif()


install(TARGETS quirewise_ebook EXPORT QuirewiseEbookTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    PATTERN "internal" EXCLUDE)
install(EXPORT QuirewiseEbookTargets
    FILE QuirewiseEbookTargets.cmake
    NAMESPACE Quirewise::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/QuirewiseEbook")

configure_package_config_file(
    cmake/QuirewiseEbookConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseEbookConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/QuirewiseEbook")
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseEbookConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseEbookConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseEbookConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/QuirewiseEbook")

if(BUILD_TESTING)
    add_executable(quirewise_ebook_write_test tests/write_test.c)
    target_compile_features(quirewise_ebook_write_test PRIVATE c_std_11)
    target_link_libraries(quirewise_ebook_write_test PRIVATE Quirewise::Ebook)
    add_test(NAME quirewise_ebook_write COMMAND quirewise_ebook_write_test)

    add_executable(quirewise_ebook_test tests/ebook_test.c)
    target_compile_features(quirewise_ebook_test PRIVATE c_std_11)
    target_link_libraries(quirewise_ebook_test PRIVATE Quirewise::Ebook)
    add_test(NAME quirewise_ebook COMMAND quirewise_ebook_test)

    foreach(_qw_extra_test IN ITEMS mdict mdict_engine12 mdx_link mdx_mdd_image archive_write)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/${_qw_extra_test}_test.c")
            add_executable(quirewise_ebook_${_qw_extra_test}_test tests/${_qw_extra_test}_test.c)
            target_compile_features(quirewise_ebook_${_qw_extra_test}_test PRIVATE c_std_11)
            target_include_directories(quirewise_ebook_${_qw_extra_test}_test PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/src/v03/ebook/src"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/v03/ebook/src/core"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/v03/ebook/src/formats/mdict"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/v03/ebook/src/formats/text")
            target_link_libraries(quirewise_ebook_${_qw_extra_test}_test PRIVATE Quirewise::Ebook)
            if(_qw_extra_test STREQUAL "mdict_engine12")
                target_compile_definitions(quirewise_ebook_${_qw_extra_test}_test PRIVATE QUIREWISE_EBOOK_ENGINE12_MDX="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/engine12.mdx")
            elseif(_qw_extra_test STREQUAL "mdx_link")
                target_compile_definitions(quirewise_ebook_${_qw_extra_test}_test PRIVATE QUIREWISE_EBOOK_LINKS_MDX="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/links.mdx")
            elseif(_qw_extra_test STREQUAL "mdx_mdd_image")
                target_compile_definitions(quirewise_ebook_${_qw_extra_test}_test PRIVATE QUIREWISE_EBOOK_IMAGES_MDX="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/images.mdx" QUIREWISE_EBOOK_TINY_MDD="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/tiny.mdd")
            endif()
            add_test(NAME quirewise_ebook_${_qw_extra_test} COMMAND quirewise_ebook_${_qw_extra_test}_test)
        endif()
    endforeach()
endif()

if(QUIREWISE_BUILD_SHARED AND WIN32)
    set_target_properties(quirewise_ebook PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()


