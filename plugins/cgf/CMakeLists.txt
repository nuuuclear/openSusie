add_library(cgf INTERFACE)
target_include_directories(cgf INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/external"
)

add_library(openSusie_cgf SHARED
    osp_cgf.cpp
)
if(CMAKE_SIZEOF_VOID_P EQUAL 4 AND MSVC)
    target_sources(openSusie_cgf PRIVATE
        SusiePlugin32.def
    )
else()
    openSusie_configure_susie_plugin(openSusie_cgf)
endif()

target_link_libraries(openSusie_cgf PRIVATE
    openSusie_susie_sdk
    cgf
)

set_target_properties(openSusie_cgf PROPERTIES
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${openSusie_plugin_output_directory}"
    LIBRARY_OUTPUT_DIRECTORY "${openSusie_plugin_output_directory}"
    SUFFIX ".spi"
)

install(TARGETS openSusie_cgf
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}/plugins"
    LIBRARY DESTINATION "${CMAKE_INSTALL_BINDIR}/plugins"
)