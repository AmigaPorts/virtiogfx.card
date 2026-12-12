# SPDX-License-Identifier: MPL-2.0
file(READ "${CARD_PRAGMAS}" header)

function(check_vector name offset)
    string(FIND "${header}" "amicall(VirtioGfxCardBase, ${offset}, ${name}(a0,a1))" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "${name} vector offset or register assignment changed")
    endif()
endfunction()

check_vector(FindCard 0x1e)
check_vector(InitCard 0x24)
