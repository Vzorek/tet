# Has the browser keep a page's folder: puts the service worker there, with all the files listed. Also for other pages (flasher, app).
# cmake -DOUT=<the folder> -DNAME=<what the page's copies are called> [-DISOLATED=ON] -P keep.cmake
# ISOLATED: what it serves is isolated from other sites (Cross-Origin-Opener-Policy and -Embedder-Policy), as a host such as GitHub
# Pages cannot say: the app's compiler needs it (docs/flasher.md#the-site).
if(ISOLATED)
    set(ISOLATED true)
else()
    set(ISOLATED false)
endif()
file(REMOVE ${OUT}/sw.js)
file(GLOB_RECURSE names RELATIVE ${OUT} ${OUT}/*)
set(FILES "")
foreach(name ${names})
    file(SHA256 ${OUT}/${name} hash)
    string(APPEND FILES "  '${name}': '${hash}',\n")
endforeach()
string(SHA256 VERSION "${FILES}")
configure_file(${CMAKE_CURRENT_LIST_DIR}/sw.js ${OUT}/sw.js @ONLY)
