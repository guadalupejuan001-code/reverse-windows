set(PRIME_OPENSSL_ROOT "" CACHE PATH "Architecture-matched OpenSSL static installation prefix")
set(PRIME_LIBTPMS_ROOT "" CACHE PATH "Architecture-matched libtpms static installation prefix")

function(reverse_windows_link_platform_security target visibility)
  if(NOT PRIME_OPENSSL_ROOT AND NOT PRIME_LIBTPMS_ROOT)
    return()
  endif()

  set(prime_crypto "${PRIME_OPENSSL_ROOT}/lib/libcrypto.a")
  if(NOT PRIME_OPENSSL_ROOT OR NOT EXISTS "${prime_crypto}" OR
      NOT EXISTS "${PRIME_OPENSSL_ROOT}/include/openssl/evp.h")
    message(FATAL_ERROR "PRIME_OPENSSL_ROOT must contain lib/libcrypto.a and the OpenSSL headers")
  endif()

  if(PRIME_LIBTPMS_ROOT)
    set(prime_tpms "${PRIME_LIBTPMS_ROOT}/lib/libtpms.a")
    if(NOT EXISTS "${prime_tpms}" OR NOT EXISTS "${PRIME_LIBTPMS_ROOT}/include/libtpms/tpm_library.h")
      message(FATAL_ERROR "PRIME_LIBTPMS_ROOT must contain lib/libtpms.a and the libtpms headers")
    endif()
    target_include_directories(${target} SYSTEM ${visibility} "${PRIME_LIBTPMS_ROOT}/include")
    target_compile_definitions(${target} ${visibility} PRIME_HAVE_LIBTPMS=1)
    target_link_libraries(${target} ${visibility} "${prime_tpms}")
  endif()

  target_include_directories(${target} SYSTEM ${visibility} "${PRIME_OPENSSL_ROOT}/include")
  target_compile_definitions(${target} ${visibility} PRIME_HAVE_OPENSSL=1)
  set(prime_crypto_pc "${PRIME_OPENSSL_ROOT}/lib/pkgconfig/libcrypto.pc")
  if(EXISTS "${prime_crypto_pc}")
    find_package(PkgConfig REQUIRED)
    execute_process(
      COMMAND "${PKG_CONFIG_EXECUTABLE}" --static --libs "${prime_crypto_pc}"
      OUTPUT_VARIABLE prime_crypto_flags OUTPUT_STRIP_TRAILING_WHITESPACE
      COMMAND_ERROR_IS_FATAL ANY)
    separate_arguments(prime_crypto_dependencies UNIX_COMMAND "${prime_crypto_flags}")
    list(REMOVE_ITEM prime_crypto_dependencies "-lcrypto")
  else()
    set(prime_crypto_dependencies ${CMAKE_DL_LIBS})
  endif()
  target_link_libraries(${target} ${visibility} "${prime_crypto}" ${prime_crypto_dependencies})
endfunction()
