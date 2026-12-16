# Production enables Laplace arithmetic on every vCPU. The joint-register
# reference remains available for differential runs. OFF disables dispatch
# of the reduction, product and correction in the normal machine.
option(REVERSE_WINDOWS_CI_MULSUB32_HOOK
  "Dispatch verified multiprecision rows in the VM" ON)
if(REVERSE_WINDOWS_CI_MULSUB32_HOOK)
  add_compile_definitions(MUNDO_X_CI_MULSUB32_HOOK=1)
else()
  add_compile_definitions(MUNDO_X_CI_MULSUB32_HOOK=0)
endif()
