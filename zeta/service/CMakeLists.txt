# service/ module — request-scoped context for application services
zeta_module(service
    DEPS zeta_futures zeta_log zeta_memory zeta_time
    HEADERS
    log_adapter.h
    context_executor.h
    request_task_group.h
    retry.h
    circuit_breaker.h
    bulkhead.h
    request_call.h
    propagation.h
    request_context.h
    trace_context.h
)
