# The reviewed public key is the trust anchor. Never select a signer from the supplied ZIP.
set(_official_file "${CMAKE_CURRENT_LIST_DIR}/../keys/official-plugin.pub")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_official_file}")
file(READ "${_official_file}" _official_pin)
string(STRIP "${_official_pin}" _official_pin)
string(LENGTH "${_official_pin}" _pin_length)
if(NOT _pin_length EQUAL 64 OR NOT _official_pin MATCHES "^[0-9a-f]+$"
   OR _official_pin STREQUAL "197f6b23e16c8532c6abc838facd5ea789be0c76b2920334039bfa8b3d368d61")
    message(FATAL_ERROR "Invalid official provider key in keys/official-plugin.pub")
endif()
if(NOT TONEFERRY_LOCAL_PROVIDER_ARCHIVE OR NOT EXISTS "${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}"
   OR IS_DIRECTORY "${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}")
    message(FATAL_ERROR "Official build requires a signed TONEFERRY_LOCAL_PROVIDER_ARCHIVE")
endif()
set(TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY "${_official_pin}" CACHE STRING "Pinned official Ed25519 public key")
if(NOT TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY STREQUAL _official_pin)
    message(FATAL_ERROR "Official provider key mismatch. Use a separate build directory without an overridden key.")
endif()
