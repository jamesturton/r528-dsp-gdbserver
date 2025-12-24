# R528 HiFi4 DSP GDB Server

A standalone GDB remote server for debugging the Cadence/Tensilica HiFi4 DSP
on the Allwinner R528 SoC, designed for CALL0 ABI firmware.

## Features

- **Full GDB Remote Serial Protocol** - No OpenOCD required
- **Hardware Breakpoints** - 2 instruction breakpoints (IBREAKA0/1)
- **Hardware Watchpoints** - 2 data breakpoints (DBREAKA0/1)
  - Write watchpoints
  - Read watchpoints  
  - Access watchpoints (read or write)
- **Single-stepping** - Via ICOUNT mechanism
- **Firmware Loading** - ELF and raw binary support
- **Target Description XML** - Proper register names in GDB
- **Memory Map** - GDB knows about DSP memory regions
- **CALL0 ABI** - Simplified register handling (no windowing)

## Building
```bash
# Native build (on R528)
gcc -O2 -Wall -o r528_dsp_gdbserver r528_dsp_gdbserver.c

# Cross-compile
arm-linux-gnueabihf-gcc -O2 -Wall -o r528_dsp_gdbserver r528_dsp_gdbserver.c
```

## Quick Start

### 1. Start the GDB Server
```bash
# Basic usage
sudo ./r528_dsp_gdbserver

# With firmware pre-loaded
sudo ./r528_dsp_gdbserver -l firmware.elf

# With verbose output
sudo ./r528_dsp_gdbserver -v -v

# Test mode (no hardware)
./r528_dsp_gdbserver -n -v
```

### 2. Connect with GDB

**Using Tensilica GDB (xt-gdb):**
```bash
xt-gdb firmware.elf
(gdb) target remote localhost:3333
(gdb) load
(gdb) break main
(gdb) continue
```

**Using gdb-multiarch:**
```bash
gdb-multiarch firmware.elf
(gdb) set tdesc filename xtensa-hifi4-call0.xml
(gdb) target remote localhost:3333
(gdb) load
(gdb) break main
(gdb) continue
```

## Command Line Options

| Option | Description |
|--------|-------------|
| `-p, --port PORT` | TCP port (default: 3333) |
| `-l, --load FILE` | Load firmware on startup |
| `-a, --addr ADDR` | Load address for raw binary (default: 0x28000) |
| `-v, --verbose` | Increase verbosity (repeat for more) |
| `-n, --dry-run` | Run without hardware access |
| `-h, --help` | Show help message |

## GDB Commands

### Breakpoints
```gdb
# Hardware breakpoint at address
break *0x28100
hbreak *0x28100

# Hardware breakpoint at function
break main

# List breakpoints
info breakpoints

# Delete breakpoint
delete 1
```

### Watchpoints
```gdb
# Write watchpoint (break on write)
watch *0x28200
watch my_variable

# Read watchpoint (break on read)
rwatch *0x28200

# Access watchpoint (break on read or write)
awatch *0x28200

# List watchpoints
info watchpoints
```

### Memory Access
```gdb
# Examine memory
x/10x 0x28000      # 10 hex words
x/20i 0x28000      # 20 instructions
x/s 0x28100        # String

# Write memory
set *0x28200 = 0x12345678
set {int}0x28200 = 42
```

### Registers
```gdb
# Show all registers
info registers

# Show specific register
print $pc
print $a1

# Set register
set $pc = 0x28000
set $a2 = 42
```

### Execution Control
```gdb
# Continue execution
continue
c

# Single step (instruction)
stepi
si

# Step over (next instruction)
nexti
ni

# Stop execution
Ctrl+C
```

### Monitor Commands
```gdb
# Reset DSP
monitor reset

# Halt DSP
monitor halt

# Load firmware
monitor load firmware.elf
monitor load firmware.bin 0x28000

# Show registers (quick view)
monitor regs

# Set PC directly
monitor setpc 0x28000
```

## Memory Map

| Address | Size | Description |
|---------|------|-------------|
| 0x00028000 | 96 KB | DSP Local SRAM |
| 0x40000000 | varies | Main DDR (if accessible) |

## Register Layout (CALL0 ABI)

| GDB Reg | Name | Description |
|---------|------|-------------|
| 0 | pc | Program Counter |
| 1 | a0 | Return Address |
| 2 | a1 | Stack Pointer (sp) |
| 3-8 | a2-a7 | Arguments / Return Values |
| 9-12 | a8-a11 | Scratch (caller-saved) |
| 13-16 | a12-a15 | Callee-saved |
| 17 | lbeg | Loop Begin |
| 18 | lend | Loop End |
| 19 | lcount | Loop Count |
| 20 | sar | Shift Amount |
| 21 | ps | Processor State |
| 22 | exccause | Exception Cause |
| 23 | excvaddr | Exception Virtual Address |
| 24 | debugcause | Debug Cause |
| 25 | acclo | Accumulator Low |
| 26 | acchi | Accumulator High |

## Example Debug Session
```bash
# Terminal 1: Start GDB server
$ sudo ./r528_dsp_gdbserver -v
R528 HiFi4 DSP GDB Server (CALL0 ABI)
=====================================
Hardware mapped:
  CCU:      0x02001000
  DSP CFG:  0x01700000
  DSP SRAM: 0x00028000 - 0x0003FFFF (96 KB)
GDB server on port 3333
Connect: xt-gdb -ex "target remote localhost:3333" firmware.elf
```
```bash
# Terminal 2: Debug with GDB
$ xt-gdb firmware.elf
(gdb) target remote localhost:3333
Remote debugging using localhost:3333
0x00028000 in _start ()

(gdb) load
Loading section .text, size 0x1234 lma 0x28000
Loading section .data, size 0x100 lma 0x29234
Start address 0x28000, load size 4916

(gdb) break main
Breakpoint 1 at 0x28100: file main.c, line 10.

(gdb) continue
Continuing.

Breakpoint 1, main () at main.c:10
10	    int x = 0;

(gdb) watch x
Hardware watchpoint 2: x

(gdb) continue
Continuing.

Hardware watchpoint 2: x
Old value = 0
New value = 42
12	    x = 42;

(gdb) print x
$1 = 42

(gdb) info registers
pc             0x28108  0x28108 <main+8>
a0             0x28050  163920
a1             0x3fff0  262128
a2             0x2a     42
...
```

## Firmware Development Tips

### Minimal CALL0 Startup Code
```asm
/* startup.S - Minimal DSP startup for CALL0 ABI */
    .section .reset, "ax"
    .global _start
_start:
    /* Set stack pointer */
    movi    a1, _stack_top
    
    /* Clear BSS */
    movi    a2, _bss_start
    movi    a3, _bss_end
    movi    a4, 0
1:  bge     a2, a3, 2f
    s32i    a4, a2, 0
    addi    a2, a2, 4
    j       1b
2:
    /* Call main */
    call0   main
    
    /* Halt on return */
    break   1, 15
    j       .
```

### Linker Script
```ld
/* dsp.ld - Linker script for R528 DSP */
MEMORY
{
    SRAM (rwx) : ORIGIN = 0x00028000, LENGTH = 96K
}

SECTIONS
{
    .reset 0x00028000 : {
        *(.reset)
    } > SRAM

    .text : {
        *(.text*)
    } > SRAM

    .rodata : {
        *(.rodata*)
    } > SRAM

    .data : {
        *(.data*)
    } > SRAM

    .bss : {
        _bss_start = .;
        *(.bss*)
        *(COMMON)
        _bss_end = .;
    } > SRAM

    _stack_top = ORIGIN(SRAM) + LENGTH(SRAM) - 16;
}
```

### Building Firmware
```bash
# Compile
xt-clang -O2 -mlongcalls -c main.c -o main.o
xt-clang -c startup.S -o startup.o

# Link
xt-ld -T dsp.ld startup.o main.o -o firmware.elf

# Create binary (optional)
xt-objcopy -O binary firmware.elf firmware.bin
```

## Troubleshooting

### "Permission denied" on /dev/mem
```bash
sudo ./r528_dsp_gdbserver
# Or add udev rule for non-root access
```

### GDB shows "Remote connection closed"
- Check that DSP clocks are enabled
- Verify OCD register addresses
- Try `monitor reset` and reconnect

### Breakpoint not hitting
- Ensure you have free breakpoint slots (`info breakpoints`)
- HiFi4 only has 2 hardware breakpoints
- Check that address is correct (use `disas` to verify)

### Watchpoint not triggering
- Ensure address alignment matches watchpoint size
- Only 2 watchpoints available
- Check DBREAKC configuration in verbose mode

### Wrong register values
- Ensure target XML is loaded: `set tdesc filename xtensa-hifi4-call0.xml`
- Check that you're using CALL0 ABI firmware
- Verify register mapping matches your Xtensa configuration

### Memory access fails
- Address may not be accessible from ARM side
- Check memory protection configuration
- Verify DSP is halted before memory access

## Hardware Notes

### OCD Register Access

The server accesses the DSP through memory-mapped OCD (On-Chip Debug) registers:

1. **Halt**: Write `DCR_ENABLEOCD | DCR_DEBUGINT` to DCRSET
2. **Read Register**: Execute `RSR a3, <sr>; SDR a3` sequence
3. **Write Register**: Execute `LDR a3; WSR <sr>, a3` sequence
4. **Read Memory**: Use L32I via debug instruction execution
5. **Write Memory**: Use S32I via debug instruction execution

### Debug Cause Codes

| Bit | Name | Description |
|-----|------|-------------|
| 0 | ICOUNT | Single-step completed |
| 1 | IBREAK | Instruction breakpoint hit |
| 2 | DBREAK | Data breakpoint (watchpoint) hit |
| 3 | BREAK | BREAK instruction executed |
| 4 | BREAKN | BREAK.N instruction executed |
| 5 | DEBUGINT | Debug interrupt (halt request) |

## Files

| File | Description |
|------|-------------|
| `r528_dsp_gdbserver.c` | Main GDB server source |
| `xtensa-hifi4-call0.xml` | GDB target description |
| `README.md` | This documentation |

## References

- Xtensa Instruction Set Architecture (ISA) Reference Manual
- Xtensa Debug Guide (Cadence)
- Allwinner R528 User Manual
- GDB Remote Serial Protocol Documentation
