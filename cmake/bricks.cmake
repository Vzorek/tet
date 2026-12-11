# Fetches bricks, whose components Tet builds with, at the commit in bricks.commit; its sources are in
# ${bricks_SOURCE_DIR}. -DBRICKS_DIR=<checkout>, or the environment's BRICKS_DIR, uses that checkout instead.
set(bricks_commit_file "${CMAKE_CURRENT_LIST_DIR}/../bricks.commit")
file(STRINGS "${bricks_commit_file}" bricks_commit LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${bricks_commit_file}")

if(NOT BRICKS_DIR)
    set(BRICKS_DIR "$ENV{BRICKS_DIR}")
endif()
if(BRICKS_DIR)
    get_filename_component(FETCHCONTENT_SOURCE_DIR_BRICKS "${BRICKS_DIR}" ABSOLUTE)
endif()

include(FetchContent)
FetchContent_Declare(bricks
    GIT_REPOSITORY https://github.com/haberturdeur/bricks.git
    GIT_TAG ${bricks_commit})
FetchContent_MakeAvailable(bricks)
