# Project SYKOM_QEMU
## Project Overview

This project was developed as part of the **“Computer Systems: Architecture and Programming (SYKOM)”** course at the Warsaw University of Technology, Faculty of Electronics and Information Technology.

The objective of the project was to extend an emulated SoC system with a custom hardware peripheral written in Verilog and to prepare a Linux kernel module enabling communication with this device.

The entire system was developed for the **RISC-V RV32I** architecture running inside a modified **QEMU** emulator capable of supporting student-created hardware peripherals.

---

# Project Goal

The main purpose of the project was to create a custom MMIO (Memory-Mapped I/O) peripheral integrated with the SoC system.

The peripheral was implemented in the `gpioemu.v` file and was responsible for performing 64-bit floating-point multiplication using a custom hardware-oriented numeric format.

The project consisted of three major layers:

1. Hardware layer — Verilog module integrated with the emulated SoC.
2. System layer — Linux kernel module communicating with the device through MMIO.
3. Testing layer — Verilog testbenches, user-space tests, and validation procedures.

---

# System Architecture

## QEMU Emulator and Emulated SoC

The project was executed using a dedicated emulator:

```bash
qemu-system-riscv32-sykt
```

which emulated:

- the RISC-V RV32I processor,
- the MMIO bus,
- custom peripherals created by students.

The hardware module was visible to the processor as a set of memory-mapped registers.

---

# Verilog Hardware Module — `gpioemu.v`

## Functionality

The `gpioemu.v` module implemented hardware multiplication of two 64-bit floating-point numbers.

Input arguments and the result were transferred using MMIO registers.

### Register Map

| Register | Address | Description |
|---|---|---|
| A1 LO | `0x00f0` | lower 32 bits of argument 1 |
| A1 HI | `0x00f8` | upper 32 bits of argument 1 |
| A2 LO | `0x0100` | lower 32 bits of argument 2 |
| A2 HI | `0x0108` | upper 32 bits of argument 2 |
| STATUS | `0x0110` | device status register |
| RES LO | `0x0118` | lower 32 bits of the result |
| RES HI | `0x0120` | upper 32 bits of the result |
| CTRL | `0x0128` | control register |

---

## Floating-Point Format

The hardware used a custom 64-bit floating-point format consisting of:

- 1 sign bit,
- 48-bit mantissa in `Q1.47` format,
- 15-bit exponent with bias `16383`.

The numeric value was interpreted as:

```math
(-1)^{sign} \times mantissa \times 2^{(exponent - bias - 47)}
```

---

## Finite State Machine

The module was implemented as a finite state machine responsible for:

- argument preparation,
- iterative mantissa multiplication,
- normalization,
- error handling,
- result packing.

The following states were implemented:

- `ST_IDLE`
- `ST_PREPARE`
- `ST_MUL`
- `ST_NORMALIZE`
- `ST_PACK`
- `ST_DONE`
- `ST_ERR`

---

# Linux Kernel Module — `kernel_module.c`

The second part of the project involved creating a Linux kernel driver enabling communication with the MMIO device.

The driver used:

- `ioremap()`
- `readl()`
- `writel()`

to communicate with the emulated hardware.

---

## PROCFS Interface

The driver exposed a user interface through the `/proc` filesystem.

### Created Files

| File | Function |
|---|---|
| `a1goba` | write first argument |
| `a2goba` | write second argument |
| `ctgoba` | control the hardware module |
| `regoba` | read computation result |
| `stgoba` | read device status |

The user could perform hardware operations directly from Linux userspace by reading and writing these PROCFS entries.

---

# Buildroot and Linux System

The project used the **Buildroot** environment to build:

- the Linux kernel,
- the root filesystem,
- the kernel module,
- system images for the emulated SoC.

The generated files included:

- `Image`
- `rootfs.ext2`
- `fw_jump.elf`

which were later executed inside the QEMU emulator.

---

# Testing

The project was tested on multiple levels.

## Verilog Testbench

A dedicated testbench:

```bash
gpioemu_tb.v
```

was prepared to verify:

- register read/write operations,
- finite state machine behavior,
- multiplication correctness,
- status and error handling.

---

## User-Space Tests

Additionally, a user-space C application:

```bash
main.c
```

was developed to:

- communicate with the hardware module,
- execute computations,
- validate results,
- analyze floating-point representation errors.

---

# Technologies and Tools

The project used the following technologies:

- Verilog
- Linux Kernel Modules
- QEMU
- RISC-V RV32I
- MMIO
- PROCFS
- Buildroot
- GTKWave
- C language
- Git

---

# Summary

The project combined low-level programming, digital hardware design, and operating system integration with custom hardware peripherals.

The most important aspect of the project was the implementation of a complete communication pipeline:

```text
User Application
        ↓
PROCFS
        ↓
Linux Kernel Module
        ↓
MMIO
        ↓
Verilog Module
        ↓
QEMU
        ↓
Emulated RISC-V SoC
```
