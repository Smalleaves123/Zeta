if(NOT EXISTS "${APP}")
    message(FATAL_ERROR "Task application was not built: ${APP}")
endif()

set(input_file "${CMAKE_CURRENT_BINARY_DIR}/tenant_task_cli_input.txt")
string(REPEAT "x" 1049089 oversized)
file(WRITE "${input_file}"
    "submit acme daily 1000 one two\n"
    "submit beta daily 1000 independent\n"
    "wait 5000\n"
    "get acme daily\n"
    "get beta daily\n"
    "submit acme daily 1000 duplicate\n"
    "stats acme\n"
    "get beta missing\n"
    "forget acme daily\n"
    "get acme daily\n"
    "submit acme bad nope input\n"
    "wait -1\n"
    "stats acme extra\n"
    "${oversized}\n"
    "submit acme empty 1000\n"
    "wait 5000\n"
    "get acme empty\n"
    "quit drain\n")
execute_process(COMMAND "${APP}" INPUT_FILE "${input_file}"
    OUTPUT_VARIABLE output ERROR_VARIABLE errors RESULT_VARIABLE result TIMEOUT 15)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "CLI failed (${result}): ${errors}\n${output}")
endif()
foreach(expected IN ITEMS
    "acme/daily state=succeeded attempts=1[^\n]*bytes=7 lines=1 words=2"
    "beta/daily state=succeeded attempts=1[^\n]*bytes=11 lines=1 words=1"
    "ALREADY_EXISTS: task id exists"
    "acme queued=0 running=0 retained=1 input_memory_bytes=0"
    "NOT_FOUND: task not found"
    "INVALID_ARGUMENT: expected tenant, id, timeout"
    "INVALID_ARGUMENT: expected timeout"
    "INVALID_ARGUMENT: unknown command or invalid arguments"
    "RESOURCE_EXHAUSTED: command too long"
    "acme/empty state=succeeded attempts=1[^\n]*bytes=0 lines=0 words=0")
    if(NOT output MATCHES "${expected}")
        message(FATAL_ERROR "Missing '${expected}' in CLI output:\n${output}")
    endif()
endforeach()

file(WRITE "${input_file}"
    "submit acme missing 1000 x\n"
    "submit custom one 1000 one\nwait 5000\nget custom one\nquit cancel\n")
execute_process(COMMAND "${APP}" --tenant custom --workers 1
    INPUT_FILE "${input_file}" OUTPUT_VARIABLE output RESULT_VARIABLE result TIMEOUT 10)
if(NOT result EQUAL 0 OR NOT output MATCHES "NOT_FOUND: tenant not found" OR
    NOT output MATCHES "custom/one state=succeeded")
    message(FATAL_ERROR "Custom tenant command failed: ${result}\n${output}")
endif()

execute_process(COMMAND "${APP}" --workers 0
    OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE result TIMEOUT 5)
if(NOT result EQUAL 2)
    message(FATAL_ERROR "Invalid worker count should exit with code 2")
endif()
file(REMOVE "${input_file}")
