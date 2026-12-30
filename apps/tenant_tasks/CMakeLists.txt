add_library(zeta_tenant_tasks task_service.cpp)
target_include_directories(zeta_tenant_tasks PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(zeta_tenant_tasks PUBLIC zeta::service)

add_executable(zeta_task_service main.cpp)
target_link_libraries(zeta_task_service PRIVATE zeta_tenant_tasks)

if(ZETA_BUILD_TESTS)
    add_executable(tenant_task_service_test task_service_test.cpp)
    target_link_libraries(tenant_task_service_test PRIVATE
        zeta_tenant_tasks Catch2::Catch2WithMain)
    add_test(NAME tenant_task_service_test COMMAND tenant_task_service_test)
    set_tests_properties(tenant_task_service_test PROPERTIES TIMEOUT 60)
    add_test(NAME tenant_task_cli_test
        COMMAND ${CMAKE_COMMAND}
            -DAPP=$<TARGET_FILE:zeta_task_service>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_test.cmake)
    set_tests_properties(tenant_task_cli_test PROPERTIES TIMEOUT 30)
endif()
