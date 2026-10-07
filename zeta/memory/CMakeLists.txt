# memory/ module — buffers, pools, views, and callable adapters
zeta_module(memory
    DEPS zeta_status zeta_time
    HEADERS
    ${CMAKE_CURRENT_SOURCE_DIR}/any_invocable.h
    ${CMAKE_CURRENT_SOURCE_DIR}/bind_front.h
    ${CMAKE_CURRENT_SOURCE_DIR}/budget_allocator.h
    ${CMAKE_CURRENT_SOURCE_DIR}/byte_buffer.h
    ${CMAKE_CURRENT_SOURCE_DIR}/function_ref.h
    ${CMAKE_CURRENT_SOURCE_DIR}/internal/cpu_budget_scope.h
    ${CMAKE_CURRENT_SOURCE_DIR}/memory_pool.h
    ${CMAKE_CURRENT_SOURCE_DIR}/object_pool.h
    ${CMAKE_CURRENT_SOURCE_DIR}/resource_budget.h
    ${CMAKE_CURRENT_SOURCE_DIR}/span.h
)
