# The build output and the install prefix can both be shared with other software.
# Only retire files found on disk that were tracked by a previous package.
function(prune_bundled_mods root inventory)
    cmake_path(NORMAL_PATH root)
    cmake_path(GET root PARENT_PATH parent)
    cmake_path(GET parent PARENT_PATH share)
    if(IS_SYMLINK "${share}" OR IS_SYMLINK "${parent}" OR
       IS_SYMLINK "${root}" OR IS_SYMLINK "${root}.list")
        message(FATAL_ERROR "Refusing to update linked bundled mod output at ${root}")
    endif()
    cmake_policy(PUSH)
    cmake_policy(SET CMP0009 NEW) # Do not traverse directory symlinks.
    file(GLOB_RECURSE installed LIST_DIRECTORIES true RELATIVE "${root}" "${root}/*")
    cmake_policy(POP)
    foreach(path IN LISTS installed)
        if(IS_SYMLINK "${root}/${path}")
            message(FATAL_ERROR "Refusing to update linked bundled mod path ${root}/${path}")
        endif()
    endforeach()

    if(EXISTS "${root}.list")
        file(STRINGS "${root}.list" previous)
        file(STRINGS "${inventory}" current)
        foreach(path IN LISTS installed)
            list(FIND previous "${path}" old)
            list(FIND current "${path}" new)
            if(NOT old EQUAL -1 AND new EQUAL -1 AND NOT IS_DIRECTORY "${root}/${path}")
                file(REMOVE "${root}/${path}")
            endif()
        endforeach()
        # install(FILES) can skip a changed list with the same timestamp.
        if(NOT "${previous}" STREQUAL "${current}")
            file(REMOVE "${root}.list")
        endif()
    endif()
endfunction()

prune_bundled_mods("${mods_output}" "${mods_list}")
