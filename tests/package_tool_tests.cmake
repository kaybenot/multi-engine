# me-package: keygen, sign and pack of a package repository, and what is refused (docs/design/package-registry.md).
#   cmake -DME_PACKAGE=<the tool> -DWORK_DIR=<folder> -P package_tool_tests.cmake
file(REMOVE_RECURSE "${WORK_DIR}")
set(repo "${WORK_DIR}/repo")
file(WRITE "${repo}/package.json" "{\"id\": \"com.example.tool\", \"version\": \"1.0.0\", \"engine\": \"0.6.0\"}\n")
file(WRITE "${repo}/Scripts/Shared/Hello.cs" "class Hello {}\n")
file(WRITE "${repo}/Assets/Box.mesh.meta" "{}\n")
file(WRITE "${repo}/.gitignore" "signature.json\n")
file(WRITE "${repo}/.github/workflows/release.yml" "name: Release\n")

# runs me-package in the repository; its output must contain `expected`
function(me_package fails expected)
    execute_process(COMMAND "${ME_PACKAGE}" ${ARGN} WORKING_DIRECTORY "${repo}" RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if((fails AND result EQUAL 0) OR (NOT fails AND NOT result EQUAL 0))
        message(FATAL_ERROR "me-package ${ARGN}: exit code ${result}\n${out}${err}")
    endif()
    string(FIND "${out}${err}" "${expected}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "me-package ${ARGN}: expected '${expected}' in\n${out}${err}")
    endif()
endfunction()

me_package(FALSE "Public key: ed25519:" keygen my.key)
me_package(TRUE "exists already" keygen my.key)
me_package(FALSE "Signed 2 files" sign . my.key)
me_package(TRUE "is inside the package" pack . out)
me_package(FALSE ">=0.6.0" pack . ../out)
me_package(FALSE "com.example.tool-1.0.0.tar.gz" pack .)  # beside the package, not into it

# the archive: the package with its .meta files, nothing of the repository, above all no key
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar tzf "${WORK_DIR}/out/com.example.tool-1.0.0.tar.gz" OUTPUT_VARIABLE files)
foreach(file "package.json" "signature.json" "Scripts/Shared/Hello.cs" "Assets/Box.mesh.meta")
    if(NOT files MATCHES "${file}")
        message(FATAL_ERROR "${file} is not in the archive:\n${files}")
    endif()
endforeach()
if(files MATCHES "\\.key|\\.git")
    message(FATAL_ERROR "files of the repository are in the archive:\n${files}")
endif()

# a key under another name would be published
file(COPY_FILE "${repo}/my.key" "${repo}/secret.txt")
me_package(TRUE "move it out" sign . secret.txt)
file(REMOVE "${repo}/secret.txt")
# changed after signing
file(APPEND "${repo}/Scripts/Shared/Hello.cs" "// changed\n")
me_package(TRUE "sign the package again" pack . ../out)
# compiled code fits one 0.x version of the engine
file(WRITE "${repo}/package.json" "{\"id\": \"com.example.tool\", \"version\": \"1.1.0\", \"engine\": \"0.6.0\", \"native\": [\"runtime\"]}\n")
me_package(FALSE "Signed 2 files" sign . my.key)
me_package(FALSE "^0.6.0" pack . ../out)
