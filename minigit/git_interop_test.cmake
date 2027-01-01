cmake_minimum_required(VERSION 3.18)

string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef suffix)
set(fixture "${CMAKE_CURRENT_BINARY_DIR}/git-interop-${suffix}")
file(MAKE_DIRECTORY "${fixture}")
file(WRITE "${fixture}/gitconfig" "")
set(ENV{GIT_CONFIG_GLOBAL} "${fixture}/gitconfig")
set(ENV{GIT_CONFIG_NOSYSTEM} 1)

function(run_git output)
  execute_process(COMMAND "${GIT}" ${ARGN} RESULT_VARIABLE result
    OUTPUT_VARIABLE text ERROR_VARIABLE error OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT result EQUAL 0)
    file(REMOVE_RECURSE "${fixture}")
    message(FATAL_ERROR "Git ${ARGN} failed: ${error}")
  endif()
  set(${output} "${text}" PARENT_SCOPE)
endfunction()

function(compare path expected)
  execute_process(COMMAND "${PROBE}" --inspect "${path}" RESULT_VARIABLE result
    OUTPUT_VARIABLE text ERROR_VARIABLE error)
  if(NOT result EQUAL 0 OR NOT text STREQUAL expected)
    file(REMOVE_RECURSE "${fixture}")
    message(FATAL_ERROR "MiniGit returned ${result} for ${path}: ${error}\nExpected:\n${expected}Actual:\n${text}")
  endif()
endfunction()

foreach(format IN ITEMS sha1 sha256)
  set(root "${fixture}/${format}")
  set(linked "${fixture}/${format}-linked")
  set(bare "${fixture}/${format}-bare")
  run_git(unused init -q --initial-branch=main --object-format=${format} "${root}")
  file(MAKE_DIRECTORY "${root}/nested")
  compare("${root}/nested" "worktree\nrefs/heads/main\n-\n")

  run_git(unused -C "${root}" -c user.name=MiniGit -c user.email=minigit@example.invalid
    commit -q --allow-empty -m base)
  run_git(unused -C "${root}" branch topic/published)
  run_git(unused -C "${root}" pack-refs --all)
  run_git(unused -C "${root}" worktree add -q "${linked}" topic/published)
  run_git(unused clone -q --bare "${root}" "${bare}")
  run_git(object -C "${root}" rev-parse HEAD)
  run_git(branches -C "${root}" for-each-ref "--format=%(refname:short)" refs/heads)
  compare("${root}/nested" "worktree\nrefs/heads/main\n${object}\n${branches}\n")
  compare("${linked}" "worktree\nrefs/heads/topic/published\n${object}\n${branches}\n")
  compare("${bare}" "bare\nrefs/heads/main\n${object}\n${branches}\n")

  run_git(unused -C "${root}" checkout -q --detach)
  compare("${root}/nested" "worktree\n-\n${object}\n${branches}\n")
endforeach()

file(REMOVE_RECURSE "${fixture}")
