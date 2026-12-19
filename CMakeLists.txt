cmake_minimum_required(VERSION 3.24)
# The version is set only in src/version.h.
file(STRINGS src/version.h WINMR_VERSION_LINES REGEX "^#define WINMR_VERSION_(MAJOR|MINOR|PATCH) +[0-9]+")
string(REGEX REPLACE ".*MAJOR +([0-9]+).*MINOR +([0-9]+).*PATCH +([0-9]+).*" "\\1.\\2.\\3" WINMR_VERSION "${WINMR_VERSION_LINES}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/version.h)
project(WinMR VERSION ${WINMR_VERSION} LANGUAGES C CXX RC)

if(NOT WIN32)
  message(FATAL_ERROR "WinMR requires Windows.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
# The pinned md4c is in native-dependencies.json. build.ps1 runs get-dependencies.ps1,
# which prepares native/md4c (falling back to the newest md4c if the pin disappears);
# a plain CMake configure downloads the pinned archive itself.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/native-dependencies.json" WINMR_DEPENDENCIES)
string(JSON MD4C_URL GET "${WINMR_DEPENDENCIES}" md4c url)
string(JSON MD4C_SHA256 GET "${WINMR_DEPENDENCIES}" md4c sha256)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/native/md4c/src/md4c.c")
  set(FETCHCONTENT_SOURCE_DIR_MD4C "${CMAKE_CURRENT_SOURCE_DIR}/native/md4c")
endif()
FetchContent_Declare(md4c
  URL "${MD4C_URL}"
  URL_HASH SHA256=${MD4C_SHA256}
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR unused
)
FetchContent_MakeAvailable(md4c)
add_library(winmr_parser STATIC
  "${md4c_SOURCE_DIR}/src/md4c.c"
  "${md4c_SOURCE_DIR}/src/entity.c"
)
target_include_directories(winmr_parser PUBLIC "${md4c_SOURCE_DIR}/src")
target_compile_definitions(winmr_parser PRIVATE _CRT_SECURE_NO_WARNINGS)

# PDFio reads the bookmarks (outline) of PDF files; zlib inflates its object streams.
# Both are pinned in native-dependencies.json and compiled in, so no DLL is added.
foreach(dep pdfio zlib)
  string(TOUPPER ${dep} DEP)
  string(JSON ${DEP}_URL GET "${WINMR_DEPENDENCIES}" ${dep} url)
  string(JSON ${DEP}_SHA256 GET "${WINMR_DEPENDENCIES}" ${dep} sha256)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/native/${dep}/dependency.stamp")
    set(FETCHCONTENT_SOURCE_DIR_${DEP} "${CMAKE_CURRENT_SOURCE_DIR}/native/${dep}")
  endif()
  FetchContent_Declare(${dep}
    URL "${${DEP}_URL}"
    URL_HASH SHA256=${${DEP}_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR unused
  )
endforeach()
FetchContent_MakeAvailable(pdfio zlib)
set(WINMR_ZLIB_SOURCES adler32 compress crc32 deflate infback inffast inflate inftrees trees uncompr zutil)
list(TRANSFORM WINMR_ZLIB_SOURCES PREPEND "${zlib_SOURCE_DIR}/")
list(TRANSFORM WINMR_ZLIB_SOURCES APPEND ".c")
add_library(winmr_zlib STATIC ${WINMR_ZLIB_SOURCES})
target_include_directories(winmr_zlib PUBLIC "${zlib_SOURCE_DIR}")
target_compile_definitions(winmr_zlib PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
set(WINMR_PDFIO_SOURCES aes array common content crypto dict file md5 object page rc4 sha256 stream string token value)
list(TRANSFORM WINMR_PDFIO_SOURCES PREPEND "${pdfio_SOURCE_DIR}/pdfio-")
list(TRANSFORM WINMR_PDFIO_SOURCES APPEND ".c")
add_library(winmr_pdfio STATIC ${WINMR_PDFIO_SOURCES} "${pdfio_SOURCE_DIR}/ttf.c" src/pdfioopen.c src/pdfiostring.c)
target_include_directories(winmr_pdfio PUBLIC "${pdfio_SOURCE_DIR}")
# PDFio opens files with _open, which takes ANSI paths; src/pdfioopen.c takes UTF-8.
target_compile_definitions(winmr_pdfio PRIVATE _CRT_SECURE_NO_WARNINGS _open=winmr_pdfio_open)
target_link_libraries(winmr_pdfio PUBLIC winmr_zlib advapi32)
if(MSVC)
  # /W0 rather than /w: the Visual Studio generator maps /W0 to the project's
  # warning level, where /w would override its default /W1 (warning D9025).
  target_compile_options(winmr_zlib PRIVATE /W0)
  target_compile_options(winmr_pdfio PRIVATE /W0 /utf-8)
endif()

add_library(winmr_document STATIC src/document.cpp src/highlight.cpp src/emoji.cpp)
target_include_directories(winmr_document PUBLIC src)
target_compile_definitions(winmr_document PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(winmr_document PUBLIC winmr_parser gdi32 user32)

# The RichEdit reader and inline pictures, shared by WinMR.exe and the
# Total Commander Lister plugin.
add_library(winmr_reader STATIC src/reader.cpp src/pictures.cpp)
target_link_libraries(winmr_reader PUBLIC winmr_document ole32 windowscodecs)

# PDF pages through Windows.Data.Pdf (C++/WinRT from the Windows SDK) and the
# bookmarks through PDFio; no extra DLL.
add_library(winmr_pdf STATIC src/pdfengine.cpp src/pdfoutline.cpp)
target_include_directories(winmr_pdf PUBLIC src)
target_compile_definitions(winmr_pdf PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_link_libraries(winmr_pdf PUBLIC windowsapp PRIVATE winmr_pdfio)

# EPUB books, unpacked with zlib and turned into Markdown for the reader.
add_library(winmr_epub STATIC src/epub.cpp)
target_link_libraries(winmr_epub PUBLIC winmr_document PRIVATE winmr_zlib)

# CC-CEDICT lookups for the translation popup (dictionary in native/cedict).
add_library(winmr_dictionary STATIC src/dictionary.cpp)
target_include_directories(winmr_dictionary PUBLIC src)
target_compile_definitions(winmr_dictionary PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
set(WINMR_CEDICT "${CMAKE_CURRENT_SOURCE_DIR}/native/cedict/cedict_ts.u8")
# Word counts read from the same folder; they only rank the results.
set(WINMR_WORD_COUNTS "${CMAKE_CURRENT_SOURCE_DIR}/native/cedict/jieba_dict.txt")

set(WINMR_OUTPUT "${CMAKE_CURRENT_SOURCE_DIR}/bin" CACHE PATH "Executable and license output directory")
# Total Commander is x64 only, so an ARM64 build makes just WinMR.exe and WinMR-convert.exe.
if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^ARM")
  set(WINMR_LISTER_DEFAULT OFF)
else()
  set(WINMR_LISTER_DEFAULT ON)
endif()
option(WINMR_LISTER "Build the Total Commander Lister plugin (WinMR.wlx64)" ${WINMR_LISTER_DEFAULT})
configure_file(src/app.manifest.in "${CMAKE_CURRENT_BINARY_DIR}/app.manifest" @ONLY)
add_executable(WinMR WIN32 src/main.cpp src/helpwindow.cpp src/pdfview.cpp src/translatepopup.cpp src/app.rc "${CMAKE_CURRENT_BINARY_DIR}/app.manifest")
target_link_libraries(WinMR PRIVATE winmr_reader winmr_pdf winmr_epub winmr_dictionary comctl32 comdlg32 shell32 shlwapi dwmapi ole32 uxtheme windowscodecs)
set_target_properties(WinMR PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${WINMR_OUTPUT}"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${WINMR_OUTPUT}"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${WINMR_OUTPUT}"
)
target_compile_definitions(WinMR PRIVATE _WIN32_WINNT=0x0A00)

# WinMR-convert.exe: converts the .txt and .epub books in a folder to Markdown.
add_executable(WinMRConvert src/convert.cpp)
target_link_libraries(WinMRConvert PRIVATE winmr_epub ole32 windowscodecs)
set_target_properties(WinMRConvert PROPERTIES
  OUTPUT_NAME WinMR-convert
  RUNTIME_OUTPUT_DIRECTORY "${WINMR_OUTPUT}"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${WINMR_OUTPUT}"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${WINMR_OUTPUT}"
)

if(WINMR_LISTER)
  # WinMR.wlx64, the Lister plugin, built next to WinMR.exe. It shows Markdown,
  # EPUB and PDF like WinMR.exe, with the same page view for PDF.
  add_library(WinMRLister SHARED src/lister.cpp src/pdfview.cpp src/lister.rc src/lister.def)
  target_link_libraries(WinMRLister PRIVATE winmr_reader winmr_pdf winmr_epub comctl32 shell32 uxtheme)
  set_target_properties(WinMRLister PROPERTIES
    OUTPUT_NAME WinMR
    SUFFIX ".wlx64"
    PDB_NAME WinMR.wlx64
    RUNTIME_OUTPUT_DIRECTORY "${WINMR_OUTPUT}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${WINMR_OUTPUT}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${WINMR_OUTPUT}"
  )
  target_compile_definitions(WinMRLister PRIVATE _WIN32_WINNT=0x0A00)

  # WinMR_wlx.zip: Total Commander offers to install a plugin from an archive
  # with pluginst.inf at its root. `file=` names the 32-bit file; 64-bit Total
  # Commander appends "64" itself.
  set(WINMR_PACKAGE "${CMAKE_CURRENT_BINARY_DIR}/lister-package")
  # The build changes into WORKING_DIRECTORY before any command runs.
  file(MAKE_DIRECTORY "${WINMR_PACKAGE}")
  add_custom_command(TARGET WinMRLister POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:WinMRLister>" "${CMAKE_CURRENT_SOURCE_DIR}/src/pluginst.inf"
      "${WINMR_PACKAGE}"
    COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" "${WINMR_PACKAGE}/LICENSE.txt"
    # PDFio and zlib are compiled into the plugin, so their notices go with it.
    COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md" "${WINMR_PACKAGE}"
    COMMAND ${CMAKE_COMMAND} -E copy "${pdfio_SOURCE_DIR}/LICENSE" "${WINMR_PACKAGE}/LICENSE-PDFio.txt"
    COMMAND ${CMAKE_COMMAND} -E rm -f "${WINMR_OUTPUT}/WinMR_wlx.zip"
    COMMAND ${CMAKE_COMMAND} -E tar cf "${WINMR_OUTPUT}/WinMR_wlx.zip" --format=zip
      WinMR.wlx64 pluginst.inf LICENSE.txt THIRD_PARTY_NOTICES.md LICENSE-PDFio.txt
    WORKING_DIRECTORY "${WINMR_PACKAGE}"
    VERBATIM
  )
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(winmr_tests test/document_test.cpp)
  target_link_libraries(winmr_tests PRIVATE winmr_document user32)
  add_test(NAME markdown_rendering COMMAND winmr_tests)
  add_executable(winmr_pdf_tests test/pdf_test.cpp)
  target_link_libraries(winmr_pdf_tests PRIVATE winmr_pdf)
  target_compile_definitions(winmr_pdf_tests PRIVATE WINMR_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/test/data")
  add_test(NAME pdf_rendering COMMAND winmr_pdf_tests)
  add_executable(winmr_epub_tests test/epub_test.cpp)
  target_link_libraries(winmr_epub_tests PRIVATE winmr_epub)
  target_compile_definitions(winmr_epub_tests PRIVATE WINMR_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/test/data")
  add_test(NAME epub_reading COMMAND winmr_epub_tests)
  add_executable(winmr_dictionary_tests test/dictionary_test.cpp)
  target_link_libraries(winmr_dictionary_tests PRIVATE winmr_dictionary)
  if(EXISTS "${WINMR_CEDICT}")
    target_compile_definitions(winmr_dictionary_tests PRIVATE WINMR_CEDICT="${WINMR_CEDICT}")
  endif()
  add_test(NAME dictionary_lookup COMMAND winmr_dictionary_tests)
endif()

if(MSVC)
  foreach(target winmr_document winmr_reader winmr_pdf winmr_epub winmr_dictionary WinMR WinMRConvert)
    target_compile_options(${target} PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
  endforeach()
  if(WINMR_LISTER)
    target_compile_options(WinMRLister PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
  endif()
  if(BUILD_TESTING)
    target_compile_options(winmr_tests PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
    target_compile_options(winmr_pdf_tests PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
    target_compile_options(winmr_epub_tests PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
    target_compile_options(winmr_dictionary_tests PRIVATE /W4 /WX /permissive- /utf-8 /EHsc)
  endif()
endif()

file(MAKE_DIRECTORY "${WINMR_OUTPUT}")
configure_file("LICENSE" "${WINMR_OUTPUT}/LICENSE.txt" COPYONLY)
configure_file("THIRD_PARTY_NOTICES.md" "${WINMR_OUTPUT}/THIRD_PARTY_NOTICES.md" COPYONLY)
configure_file("${pdfio_SOURCE_DIR}/LICENSE" "${WINMR_OUTPUT}/LICENSE-PDFio.txt" COPYONLY)
# The dictionary goes next to WinMR.exe; without it the reader just offers no translations.
if(EXISTS "${WINMR_CEDICT}")
  configure_file("${WINMR_CEDICT}" "${WINMR_OUTPUT}/cedict_ts.u8" COPYONLY)
  if(EXISTS "${WINMR_WORD_COUNTS}")
    configure_file("${WINMR_WORD_COUNTS}" "${WINMR_OUTPUT}/jieba_dict.txt" COPYONLY)
  endif()
else()
  message(WARNING "native/cedict/cedict_ts.u8 is missing (run get-dependencies.ps1); WinMR builds without the translation dictionary.")
endif()
