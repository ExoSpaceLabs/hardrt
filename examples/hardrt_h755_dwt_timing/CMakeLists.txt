cmake_minimum_required(VERSION 3.16)
project(hardrt_cm7_dwt_timing LANGUAGES C ASM)

set(STM32CUBE_H7_ROOT "" CACHE STRING "STM32CubeH7 repository path")
set(STM32_DEVICE "STM32H755xx" CACHE STRING "STM32 device define")
set(STM32_CORE "CORE_CM7" CACHE STRING "Core define")
set(HARDRT_TIMING_CASE "event_to_task" CACHE STRING "Timing case")
set_property(CACHE HARDRT_TIMING_CASE PROPERTY STRINGS
    event_to_task
    sem_isr_ready
    ready_to_task
    scheduler_decision
    yield_switch
    ready_selection
    sem_task_handoff
    mutex_pi_handoff
    irq_baseline
    irq_hp_nested
    event_isr_to_task
    notify_isr_to_task
    event_scan_none
    event_scan_one
    event_scan_all
    notify_isr_no_wake
    notify_isr_wake
)
set(HARDRT_TIMING_EVENT_HZ 1000 CACHE STRING "One-shot event rate used between samples")
set(HARDRT_TIMING_TARGET_SAMPLES 10000 CACHE STRING "Samples collected before debugger breakpoint")
set(HARDRT_TIMING_SIGNAL_WAITERS 1 CACHE STRING "Event waiters used by signal profiling cases (1..32)")

if(STM32CUBE_H7_ROOT STREQUAL "")
    set(STM32CUBE_H7_ROOT "/home/dev/STM32Cube/Repository/STM32CubeH7")
    message("-- setting STM32CUBE_H7_ROOT to default value ${STM32CUBE_H7_ROOT}")
endif()
if(NOT EXISTS "${STM32CUBE_H7_ROOT}")
    message(FATAL_ERROR "Provide a valid STM32CubeH7 path. ${STM32CUBE_H7_ROOT} does not exist.")
endif()

math(EXPR _HRT_TIMING_SIGNAL_WAITERS "${HARDRT_TIMING_SIGNAL_WAITERS}")
if(_HRT_TIMING_SIGNAL_WAITERS LESS 1 OR _HRT_TIMING_SIGNAL_WAITERS GREATER 32)
    message(FATAL_ERROR "HARDRT_TIMING_SIGNAL_WAITERS must be between 1 and 32")
endif()

if(HARDRT_TIMING_CASE STREQUAL "event_to_task")
    set(HARDRT_TIMING_CASE_ID 1)
elseif(HARDRT_TIMING_CASE STREQUAL "sem_isr_ready")
    set(HARDRT_TIMING_CASE_ID 2)
elseif(HARDRT_TIMING_CASE STREQUAL "ready_to_task")
    set(HARDRT_TIMING_CASE_ID 3)
elseif(HARDRT_TIMING_CASE STREQUAL "scheduler_decision")
    set(HARDRT_TIMING_CASE_ID 4)
elseif(HARDRT_TIMING_CASE STREQUAL "yield_switch")
    set(HARDRT_TIMING_CASE_ID 12)
elseif(HARDRT_TIMING_CASE STREQUAL "ready_selection")
    set(HARDRT_TIMING_CASE_ID 13)
elseif(HARDRT_TIMING_CASE STREQUAL "sem_task_handoff")
    set(HARDRT_TIMING_CASE_ID 14)
elseif(HARDRT_TIMING_CASE STREQUAL "mutex_pi_handoff")
    set(HARDRT_TIMING_CASE_ID 15)
elseif(HARDRT_TIMING_CASE STREQUAL "irq_baseline")
    set(HARDRT_TIMING_CASE_ID 16)
elseif(HARDRT_TIMING_CASE STREQUAL "irq_hp_nested")
    set(HARDRT_TIMING_CASE_ID 17)
elseif(HARDRT_TIMING_CASE STREQUAL "event_isr_to_task")
    set(HARDRT_TIMING_CASE_ID 5)
elseif(HARDRT_TIMING_CASE STREQUAL "notify_isr_to_task")
    set(HARDRT_TIMING_CASE_ID 6)
elseif(HARDRT_TIMING_CASE STREQUAL "event_scan_none")
    set(HARDRT_TIMING_CASE_ID 7)
elseif(HARDRT_TIMING_CASE STREQUAL "event_scan_one")
    set(HARDRT_TIMING_CASE_ID 8)
elseif(HARDRT_TIMING_CASE STREQUAL "event_scan_all")
    set(HARDRT_TIMING_CASE_ID 9)
elseif(HARDRT_TIMING_CASE STREQUAL "notify_isr_no_wake")
    set(HARDRT_TIMING_CASE_ID 10)
elseif(HARDRT_TIMING_CASE STREQUAL "notify_isr_wake")
    set(HARDRT_TIMING_CASE_ID 11)
else()
    message(FATAL_ERROR "Unknown HARDRT_TIMING_CASE=${HARDRT_TIMING_CASE}")
endif()

message("-- HARDRT_TIMING_CASE           : ${HARDRT_TIMING_CASE}")
message("-- HARDRT_TIMING_EVENT_HZ       : ${HARDRT_TIMING_EVENT_HZ}")
message("-- HARDRT_TIMING_TARGET_SAMPLES : ${HARDRT_TIMING_TARGET_SAMPLES}")
message("-- HARDRT_TIMING_SIGNAL_WAITERS : ${HARDRT_TIMING_SIGNAL_WAITERS}")

set(STM32CUBE_INCLUDE_DIRS
    ${STM32CUBE_H7_ROOT}/Drivers/CMSIS/Core/Include
    ${STM32CUBE_H7_ROOT}/Drivers/CMSIS/Device/ST/STM32H7xx/Include
    ${STM32CUBE_H7_ROOT}/Drivers/STM32H7xx_HAL_Driver/Inc
    inc
)

if(NOT CMAKE_TOOLCHAIN_FILE)
    message(FATAL_ERROR "Set -DCMAKE_TOOLCHAIN_FILE=.../arm-none-eabi.cmake")
endif()

find_package(HardRT REQUIRED)

set(MCU_OPTS
    -mcpu=cortex-m7
    -mthumb
    -mfpu=fpv5-d16
    -mfloat-abi=hard
)

add_executable(${PROJECT_NAME}.elf
    startup/startup_stm32h755xx.s
    vendor/stm32/system_stm32h7xx.c
    src/syscalls.c
    src/system.c
    src/main.c
)

if(HARDRT_TIMING_CASE STREQUAL "scheduler_decision" OR HARDRT_TIMING_CASE STREQUAL "ready_selection")
    # Diagnostic-only PendSV implementation. Defining PendSV_Handler here keeps
    # the production handler out of this image while preserving the same switch
    # algorithm and calling the unmodified hrt__schedule() directly.
    target_sources(${PROJECT_NAME}.elf PRIVATE src/timing_pendsv_handler.S)
endif()

target_include_directories(${PROJECT_NAME}.elf PRIVATE ${STM32CUBE_INCLUDE_DIRS})
target_compile_definitions(${PROJECT_NAME}.elf PRIVATE
    ${STM32_DEVICE}
    ${STM32_CORE}
    HRT_TIMING_CASE_ID=${HARDRT_TIMING_CASE_ID}
    HRT_TIMING_EVENT_HZ=${HARDRT_TIMING_EVENT_HZ}
    HRT_TIMING_TARGET_SAMPLES=${HARDRT_TIMING_TARGET_SAMPLES}
    HRT_TIMING_SIGNAL_WAITERS=${HARDRT_TIMING_SIGNAL_WAITERS}
)
target_compile_options(${PROJECT_NAME}.elf PRIVATE
    ${MCU_OPTS} -Os -ffreestanding -fno-builtin -ffunction-sections -fdata-sections
)
target_link_libraries(${PROJECT_NAME}.elf PRIVATE HardRT::hardrt)
target_link_options(${PROJECT_NAME}.elf PRIVATE
    ${MCU_OPTS}
    -T${CMAKE_SOURCE_DIR}/linker/stm32h755xx_flash_CM7.ld
    -Wl,--gc-sections
    -Wl,-Map=${PROJECT_NAME}.map
    -specs=nano.specs
    -specs=nosys.specs
    -nostartfiles
)
