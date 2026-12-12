# Makes the folder that any web host can serve, under any path: the page, with its root at the browser's USB, kept for use offline.
# cmake -DSOURCE=admin -DBUILD=<a Wasm build> [-DFLASHER=<the flasher's address, relative to the page>] -P static.cmake
set(out ${BUILD}/static)
file(REMOVE_RECURSE ${out})
file(GLOB page ${SOURCE}/web/* ${SOURCE}/offline/*.png)
file(COPY ${page} ${BUILD}/web/core.js ${BUILD}/web/core.wasm ${BUILD}/web/root.js ${BUILD}/web/root.wasm ${SOURCE}/offline/usb.js
    ${SOURCE}/offline/root-link.js ${SOURCE}/offline/manifest.webmanifest DESTINATION ${out})

file(READ ${out}/index.html html)
set(head [[<link rel="stylesheet" href="./style.css">]])
foreach(part "<html lang=\"en\">" "${head}")
    string(FIND "${html}" "${part}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "The page no longer has ${part}")
    endif()
endforeach()
set(marks "data-offline")
if(FLASHER)
    # The page's bar links to it (app.js).
    string(APPEND marks " data-flasher=\"${FLASHER}\"")
endif()
string(REPLACE "<html lang=\"en\">" "<html lang=\"en\" ${marks}>" html "${html}")
string(REPLACE "${head}" "${head}<link rel=\"manifest\" href=\"./manifest.webmanifest\"><link rel=\"icon\" href=\"./icon-192.png\">" html "${html}")
file(WRITE ${out}/index.html "${html}")

set(OUT ${out})
set(NAME tet-admin)
include(${CMAKE_CURRENT_LIST_DIR}/keep.cmake)
