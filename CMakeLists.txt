# This is the main CMAKE for build tfp_mot extension
# tfp_mot.so

AUX_SOURCE_DIRECTORY(${CMAKE_CURRENT_SOURCE_DIR}/src TGT_tfp_mot_SRC)

SET(TGT_tfp_mot_INC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

set(tfp_mot_DEF_OPTIONS ${MACRO_OPTIONS})
set(tfp_mot_COMPILE_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS} ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
set(tfp_mot_LINK_OPTIONS ${LIB_LINK_OPTIONS})

add_shared_libtarget(tfp_mot TGT_tfp_mot_SRC TGT_tfp_mot_INC
    "${tfp_mot_DEF_OPTIONS}"
    "${tfp_mot_COMPILE_OPTIONS}"
    "${tfp_mot_LINK_OPTIONS}")
set_target_properties(tfp_mot PROPERTIES PREFIX "")

install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/tfp_mot.control
    DESTINATION share/postgresql/extension/
)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/sql/tfp_mot--1.0.sql
    DESTINATION share/postgresql/extension/
)
install(TARGETS tfp_mot DESTINATION lib/postgresql)
