# bricks_components(NAME...), before project(): with -DBRICKS_DIR=<checkout>, or the environment's BRICKS_DIR, these
# bricks components come from that checkout instead of the commit in main/idf_component.yml.
function(bricks_components)
    if(NOT BRICKS_DIR)
        set(BRICKS_DIR "$ENV{BRICKS_DIR}")
    endif()
    if(NOT BRICKS_DIR)
        return()
    endif()

    get_filename_component(bricks "${BRICKS_DIR}" ABSOLUTE)
    foreach(name ${ARGN})
        list(APPEND EXTRA_COMPONENT_DIRS "${bricks}/${name}")
    endforeach()
    set(EXTRA_COMPONENT_DIRS "${EXTRA_COMPONENT_DIRS}" PARENT_SCOPE)
endfunction()
