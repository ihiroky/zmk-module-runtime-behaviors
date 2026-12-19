zephyr_include_directories(include)

# Behaviors run on the central only, like ZMK's own behavior drivers.
if((NOT CONFIG_ZMK_SPLIT) OR CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    target_sources_ifdef(CONFIG_ZMK_BEHAVIOR_RUNTIME_MOD_MORPH app PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/behaviors/behavior_runtime_mod_morph.c)

    # ZMK calls event listeners in link order. Hold-tap must see key events
    # before sticky keys and combos, and tap-dance right after combos, exactly
    # where ZMK links its own drivers. Module sources are added before ZMK's,
    # so place these two after ZMK has added its sources.
    function(runtime_behaviors_insert_source source)
        get_target_property(sources app SOURCES)
        set(index -1)
        foreach(anchor ${ARGN})
            list(FIND sources "${anchor}" index)
            if(NOT index EQUAL -1)
                break()
            endif()
        endforeach()
        if(index EQUAL -1)
            message(FATAL_ERROR "runtime behaviors: cannot place ${source} in ZMK's listener order")
        endif()
        list(INSERT sources ${index} "${source}")
        set_property(TARGET app PROPERTY SOURCES "${sources}")
    endfunction()

    # Deferred arguments are expanded when the call runs, so bake the path in now.
    function(runtime_behaviors_defer_insert file)
        set(source ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/src/behaviors/${file})
        cmake_language(EVAL CODE "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL runtime_behaviors_insert_source [[${source}]] ${ARGN})")
    endfunction()

    if(CONFIG_ZMK_BEHAVIOR_RUNTIME_HOLD_TAP)
        runtime_behaviors_defer_insert(behavior_runtime_hold_tap.c
            src/behaviors/behavior_sticky_key.c src/behaviors/behavior_caps_word.c)
    endif()
    if(CONFIG_ZMK_BEHAVIOR_RUNTIME_TAP_DANCE)
        runtime_behaviors_defer_insert(behavior_runtime_tap_dance.c src/behavior_queue.c)
    endif()

    if(CONFIG_ZMK_RUNTIME_BEHAVIORS_STUDIO_RPC)
        target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/studio/runtime_behaviors_handler.c)
        target_sources_ifdef(CONFIG_ZMK_RUNTIME_BEHAVIORS_TEST app PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/test/runtime_behaviors_rpc_test.c)

        list(APPEND CMAKE_MODULE_PATH ${ZEPHYR_BASE}/modules/nanopb)
        include(nanopb)
        set(NANOPB_GENERATE_CPP_APPEND_PATH TRUE)
        set(NANOPB_GENERATE_CPP_STANDALONE OFF)

        # Adding the generated sources to app directly causes build issues; use a library.
        zephyr_library()
        file(GLOB_RECURSE PROTO_FILES ${CMAKE_CURRENT_SOURCE_DIR}/proto/*.proto)
        nanopb_generate_cpp(proto_srcs proto_hdrs RELPATH ${CMAKE_CURRENT_SOURCE_DIR} ${PROTO_FILES})
        target_include_directories(${ZEPHYR_CURRENT_LIBRARY} PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
        target_sources(${ZEPHYR_CURRENT_LIBRARY} PRIVATE ${proto_srcs} ${proto_hdrs})
        target_include_directories(app PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/proto)
        add_dependencies(app ${ZEPHYR_CURRENT_LIBRARY})
    endif()
endif()
