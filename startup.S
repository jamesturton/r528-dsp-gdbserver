/*
 * startup.S - Minimal startup code for R528 HiFi4 DSP (CALL0 ABI)
 */

    .section .reset, "ax"
    .align 4
    .global _start
    .type _start, @function

_start:
    /*
     * Set up stack pointer
     * Stack grows downward, start at top of SRAM
     */
    movi    a1, _stack_top
    
    /*
     * Clear BSS section
     */
    movi    a2, _bss_start
    movi    a3, _bss_end
    movi    a4, 0
.Lclear_bss:
    bge     a2, a3, .Lclear_bss_done
    s32i    a4, a2, 0
    addi    a2, a2, 4
    j       .Lclear_bss
.Lclear_bss_done:

    /*
     * Initialize data section (copy from ROM if needed)
     * For RAM-only execution, this is typically not needed
     */
    
    /*
     * Set up PS register for CALL0 ABI
     * - Clear WOE (Window Overflow Enable)
     * - Set interrupt level to 0
     */
    movi    a2, 0x00040000      /* UM=1, others=0 */
    wsr     a2, ps
    rsync
    
    /*
     * Call main()
     * In CALL0 ABI, we use call0 instruction
     * Arguments go in a2-a7, return value in a2
     */
    call0   main
    
    /*
     * If main() returns, enter infinite loop with debug break
     * This allows debugger to catch unexpected returns
     */
.Lexit:
    break   1, 15               /* Debug break */
    j       .Lexit

    .size _start, . - _start


/*
 * Exception/Interrupt vectors
 * These are minimal stubs - expand as needed
 */
    .section .vector.kernel, "ax"
    .align 4
_kernel_vector:
    break   1, 1                /* Trap to debugger */
    j       _kernel_vector

    .section .vector.user, "ax"  
    .align 4
_user_vector:
    break   1, 2
    j       _user_vector

    .section .vector.double, "ax"
    .align 4
_double_vector:
    break   1, 3
    j       _double_vector
```
```
/*
 * dsp.ld - Linker script for R528 HiFi4 DSP
 * 
 * Memory map:
 *   SRAM: 0x00028000 - 0x0003FFFF (96 KB)
 */

OUTPUT_FORMAT("elf32-xtensa-le")
OUTPUT_ARCH(xtensa)
ENTRY(_start)

MEMORY
{
    /* DSP Local SRAM */
    SRAM (rwx) : ORIGIN = 0x00028000, LENGTH = 96K
}

/* Stack size */
_stack_size = 4K;

SECTIONS
{
    /* Reset vector at start of SRAM */
    .reset 0x00028000 : 
    {
        _reset_start = .;
        *(.reset)
        _reset_end = .;
    } > SRAM

    /* Exception vectors */
    .vectors : ALIGN(4)
    {
        _vectors_start = .;
        *(.vector.*)
        _vectors_end = .;
    } > SRAM

    /* Code */
    .text : ALIGN(4)
    {
        _text_start = .;
        *(.text)
        *(.text.*)
        *(.gnu.linkonce.t.*)
        _text_end = .;
    } > SRAM

    /* Literals (constants referenced by L32R) */
    .literal : ALIGN(4)
    {
        _literal_start = .;
        *(.literal)
        *(.literal.*)
        *(.gnu.linkonce.literal.*)
        _literal_end = .;
    } > SRAM

    /* Read-only data */
    .rodata : ALIGN(4)
    {
        _rodata_start = .;
        *(.rodata)
        *(.rodata.*)
        *(.gnu.linkonce.r.*)
        _rodata_end = .;
    } > SRAM

    /* Initialized data */
    .data : ALIGN(4)
    {
        _data_start = .;
        *(.data)
        *(.data.*)
        *(.gnu.linkonce.d.*)
        _data_end = .;
    } > SRAM

    /* Small data (for GP-relative addressing if used) */
    .sdata : ALIGN(4)
    {
        _sdata_start = .;
        *(.sdata)
        *(.sdata.*)
        *(.gnu.linkonce.s.*)
        _sdata_end = .;
    } > SRAM

    /* Uninitialized data */
    .bss : ALIGN(4)
    {
        _bss_start = .;
        *(.bss)
        *(.bss.*)
        *(.gnu.linkonce.b.*)
        *(COMMON)
        _bss_end = .;
    } > SRAM

    /* Stack at end of SRAM */
    .stack (NOLOAD) : ALIGN(16)
    {
        _stack_bottom = .;
        . += _stack_size;
        _stack_top = .;
    } > SRAM

    /* Heap uses remaining space */
    .heap (NOLOAD) : ALIGN(4)
    {
        _heap_start = .;
        . = ORIGIN(SRAM) + LENGTH(SRAM) - _stack_size;
        _heap_end = .;
    } > SRAM

    /* Debug info */
    .debug 0 : { *(.debug) }
    .debug_info 0 : { *(.debug_info) }
    .debug_abbrev 0 : { *(.debug_abbrev) }
    .debug_line 0 : { *(.debug_line) }
    .debug_frame 0 : { *(.debug_frame) }
    .debug_str 0 : { *(.debug_str) }
    .debug_loc 0 : { *(.debug_loc) }
    .debug_ranges 0 : { *(.debug_ranges) }

    /* Discard unneeded sections */
    /DISCARD/ :
    {
        *(.comment)
        *(.note.*)
    }
}

/* Provide symbols for C code */
PROVIDE(_sram_start = ORIGIN(SRAM));
PROVIDE(_sram_end = ORIGIN(SRAM) + LENGTH(SRAM));
PROVIDE(_sram_size = LENGTH(SRAM));
