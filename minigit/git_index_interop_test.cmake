cmake_minimum_required(VERSION 3.18)

string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef suffix)
set(fixture "${CMAKE_CURRENT_BINARY_DIR}/git-index-interop-${suffix}")
file(MAKE_DIRECTORY "${fixture}")
file(WRITE "${fixture}/gitconfig" "")
set(ENV{GIT_CONFIG_GLOBAL} "${fixture}/gitconfig")
set(ENV{GIT_CONFIG_NOSYSTEM} 1)
unset(ENV{GIT_INDEX_FILE})

function(fail message_text)
  file(REMOVE_RECURSE "${fixture}")
  message(FATAL_ERROR "${message_text}")
endfunction()

function(run_git output)
  execute_process(COMMAND "${GIT}" ${ARGN} RESULT_VARIABLE result
    OUTPUT_VARIABLE text ERROR_VARIABLE error OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT result EQUAL 0)
    fail("Git ${ARGN} failed: ${error}")
  endif()
  set(${output} "${text}" PARENT_SCOPE)
endfunction()

function(compare root version)
  set(expected "${fixture}/expected")
  set(actual "${fixture}/actual")
  execute_process(COMMAND "${GIT}" -C "${root}" ls-files --stage -z
    RESULT_VARIABLE result OUTPUT_FILE "${expected}" ERROR_VARIABLE error)
  if(NOT result EQUAL 0)
    fail("Git ls-files failed for ${root}: ${error}")
  endif()
  execute_process(COMMAND "${PROBE}" --inspect "${root}" "${actual}"
    RESULT_VARIABLE result OUTPUT_VARIABLE actual_version OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_VARIABLE error)
  if(NOT result EQUAL 0 OR NOT "${actual_version}" STREQUAL "${version}")
    fail("MiniGit returned ${result} and index version '${actual_version}' for ${root}, expected ${version}: ${error}")
  endif()
  execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${expected}" "${actual}"
    RESULT_VARIABLE result)
  if(NOT result EQUAL 0)
    fail("MiniGit index does not match Git ls-files --stage -z for ${root}")
  endif()
endfunction()

foreach(format IN ITEMS sha1 sha256)
  foreach(version IN ITEMS 2 3 4)
    set(root "${fixture}/${format}-v${version}")
    run_git(unused init -q --initial-branch=main --object-format=${format} "${root}")
    file(WRITE "${root}/file with spaces.txt" "sample file\n")
    run_git(unused -C "${root}" add -- "file with spaces.txt")
    run_git(blob -C "${root}" rev-parse ":file with spaces.txt")
    run_git(unused -C "${root}" -c user.name=MiniGit -c user.email=minigit@example.invalid commit -q -m base)
    run_git(commit -C "${root}" rev-parse HEAD)
    string(REPEAT "x" 140 long_name)
    file(WRITE "${fixture}/entries"
      "100755 ${blob}\texecutable\n120000 ${blob}\tlink\n160000 ${commit}\tsubmodule\n"
      "100644 ${blob} 1\tconflict\n100644 ${blob} 2\tconflict\n100644 ${blob} 3\tconflict\n"
      "100644 ${blob}\tshared/${long_name}a\n100644 ${blob}\tshared/${long_name}b\n"
      "100644 ${blob}\tz-last\n")
    execute_process(COMMAND "${GIT}" -C "${root}" update-index --index-info
      INPUT_FILE "${fixture}/entries" RESULT_VARIABLE result ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
      fail("Git update-index failed for ${root}: ${error}")
    endif()
    if(version GREATER 2)
      file(WRITE "${root}/intent" "worktree only\n")
      run_git(unused -C "${root}" add --intent-to-add intent)
      run_git(unused -C "${root}" update-index --skip-worktree -- "file with spaces.txt")
    endif()
    run_git(unused -C "${root}" update-index --index-version=${version})
    compare("${root}" "${version}")

    if(version EQUAL 4)
      set(linked "${fixture}/${format}-linked")
      run_git(unused -C "${root}" worktree add --detach -q "${linked}")
      file(WRITE "${linked}/linked.txt" "linked worktree\n")
      run_git(unused -C "${linked}" add linked.txt)
      run_git(unused -C "${linked}" update-index --index-version=4)
      compare("${linked}" 4)
      compare("${root}" 4)
    endif()
  endforeach()
endforeach()

file(REMOVE_RECURSE "${fixture}")
