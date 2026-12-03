add_library(audacious_vgmstream SHARED
	plugin.h
	vfs.h
	plugin.cc
	vfs.cc)

# Link to the vgmstream library and audacious library
target_link_libraries(audacious_vgmstream PRIVATE libvgmstream
	PkgConfig::AUDACIOUS
	PkgConfig::GLIB
)

setup_target(audacious_vgmstream TRUE)

# Remove the prefix and set output name
set_target_properties(audacious_vgmstream PROPERTIES
	PREFIX ""
	OUTPUT_NAME "vgmstream")

target_compile_definitions(audacious_vgmstream PRIVATE
	VGMSTREAM_VERSION="${VGMSTREAM_VERSION}")

# Make sure that the binary directory is included (for version.h).
target_include_directories(audacious_vgmstream PRIVATE ${VGM_BINARY_DIR})

# Make sure that whatever compiler we use can handle these features
target_compile_features(audacious_vgmstream PRIVATE
	cxx_auto_type
	cxx_constexpr
	cxx_decltype
	cxx_defaulted_move_initializers
	cxx_deleted_functions
	cxx_nullptr
	cxx_rvalue_references
	cxx_static_assert
	cxx_strong_enums
	cxx_variadic_macros
	cxx_variadic_templates)

# Install the plugin
install(TARGETS audacious_vgmstream
	DESTINATION ${AUDACIOUS_PLUGIN_DIR}/Input)
