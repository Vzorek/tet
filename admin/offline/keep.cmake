# Has the browser keep a page's folder: puts the service worker there, with all the files listed. Also for other pages (tet/flasher).
# cmake -DOUT=<the folder> -DNAME=<what the page's copies are called> -P keep.cmake
file(REMOVE ${OUT}/sw.js)
file(GLOB_RECURSE names RELATIVE ${OUT} ${OUT}/*)
set(FILES "")
foreach(name ${names})
    file(SHA256 ${OUT}/${name} hash)
    string(APPEND FILES "  '${name}': '${hash}',\n")
endforeach()
string(SHA256 VERSION "${FILES}")
configure_file(${CMAKE_CURRENT_LIST_DIR}/sw.js ${OUT}/sw.js @ONLY)
