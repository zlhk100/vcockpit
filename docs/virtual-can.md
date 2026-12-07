<!--
SPDX-License-Identifier: CC-BY-4.0
Copyright (C) 2026 Lei Zhou
-->

# How a CAN frame leaves a virtual ECU

A virtual ECU is only as useful as the bus it is attached to. Software that reads signals from other ECUs does not care
whether the sender is a board on a bench or a program in a virtual machine, as long as the frames arrive where it
listens. What changes is everything underneath: who executes the guest's instructions, who plays the part of the CAN
controller, and where the virtual bus meets the host's real network stack.

This page follows one CAN frame from vcockpit's virtual chassis ECU to the host and back, read from the sources of the
versions vcockpit uses: QEMU 9.2.4, Zephyr 4.5.0 and Linux 6.8. It compares the two ways QEMU can run a guest:
instruction emulation (TCG), which vcockpit's vECU uses, and hardware virtualization with KVM, which the cockpit's
QNX and Debian guests use.

## The pieces

| Piece | What it is | Where |
|---|---|---|
| Zephyr's Kvaser driver | Programs a Kvaser PCIcan card's SJA1000 CAN controller through x86 I/O ports | Zephyr `drivers/can/can_kvaser_pci.c` |
| `kvaser_pci` | QEMU's model of that card: three PCI I/O BARs, BAR 1 holding the SJA1000's registers | QEMU `hw/net/can/can_kvaser_pci.c`, `can_sja1000.c` |
| `can-bus` | A software bus inside QEMU; it hands each frame to every client except the sender | QEMU `net/can/can_core.c` |
| `can-host-socketcan` | A client of that bus holding a raw CAN socket on a host interface | QEMU `net/can/can_socketcan.c` |
| `vcan0` | A Linux virtual CAN interface: every raw socket bound to it receives every frame | Linux `vcan` driver |

The card is a fully emulated device, a register-exact model of real hardware, not a paravirtual one. QEMU 9.2.4 lists
the virtio CAN device's ID in its table of virtio names but does not implement the device, and Zephyr 4.5.0 has no
virtio CAN driver, so an emulated card is the path both sides support.

## Sending a frame

```
           TCG (instruction emulation)                    KVM on AMD SVM (hardware virtualization)
 ═══════════════════════════════════════════════   ═══════════════════════════════════════════════════
 GUEST   driver writes a register: x86 OUT           same driver, same OUT
           │ never executed natively                    │ executed natively in guest mode
           ▼                                            ▼
 CPU     QEMU's translator turned OUT into a        the CPU intercepts the I/O instruction:
         call to a C helper, helper_outb,           #VMEXIT, exit code SVM_EXIT_IOIO
         ahead of time                                  ▼
           │                                    KERNEL KVM: io_interception → kvm_fast_pio → no in-kernel
           │                                          device on this port → exit to user space with
           │                                          KVM_EXIT_IO
           ▼                                            ▼
 QEMU    the vCPU thread runs the translated        the vCPU thread's ioctl(KVM_RUN) returns;
         code: helper_outb → write to the guest's   kvm_handle_io → write to the guest's I/O
         I/O address space                          address space
 ─────────────────────────────── the same code from here down ───────────────────────────────────────
           ▼
         QEMU's big lock taken if not held → Kvaser card's BAR 1 region → SJA1000 model
           → transmit command → can_bus_client_send → can-bus hands it to can-host-socketcan
           → write() on its raw socket, still on the vCPU thread
 ─────────────────────────────────────────────────────────────────────────────────────────────────────
 HOST    vcan0 → every raw socket bound to it (candump, the Kuksa CAN provider)
```

Under TCG there is no trap at all: the guest's code never runs natively, so the "trap" is an ordinary function call
that the translator placed where the `OUT` instruction was. Under KVM the same access is a real exit from guest mode,
handled first by the kernel and then by QEMU. Both arrive at the same device model, which is why changing the
accelerator does not change the CAN path itself.

## Receiving a frame

```
 HOST    a process writes a frame to vcan0
           ▼
 QEMU    main-loop thread (holding QEMU's big lock while it runs handlers): the bridge's socket is readable
           → can-bus → SJA1000 model fills its receive buffer → raises its interrupt line
           → Kvaser card → PCI interrupt → ICH9 bridge: PCI interrupt n → system interrupt line 16 + n
 ─────────────────────────────── the paths split here ───────────────────────────────────────────────
           TCG                                            KVM (q35's default: interrupt controller in the kernel)
           ▼                                              ▼
         QEMU's emulated I/O APIC and local APIC       KVM_IRQ_LINE → the kernel's I/O APIC → local APIC
         → the interrupt is requested from the          → with AVIC off (the 6.8 default), KVM marks an event
         main-loop thread, so the vCPU thread is         pending and kicks the vCPU; the next entry into the
         kicked: at the start of its next translated     guest injects the interrupt
         block it leaves to the CPU loop, which
         delivers the interrupt
           ▼                                              ▼
 GUEST   Zephyr's interrupt handler reads the receive registers with x86 IN: helper calls under TCG,
         I/O exits under KVM, as in the sending path
```

## What "virtual" changes

- **No bit timing and no arbitration.** The bitrate the driver sets is accepted and has no effect; frames move as fast
  as the processes run, and identifier priority never decides anything because two frames never contend.
- **No acknowledgement and no error frames.** QEMU's SJA1000 model ignores the bus's result, so a guest sees no send
  failure even when nothing receives its frames.
- **One flat bus.** Every process that can open `vcan0` sees and can send every frame. That is fine on a development
  host and is not how a vehicle network is protected.
- **Classic CAN only** in this setup: 11-bit identifiers and 8-byte frames.

## In vcockpit

The vECU runs under TCG, as Zephyr's own QEMU board does: its board files select no accelerator. In vcockpit's setup
the vECU does not boot under KVM, so the comparison above is a reading of the code, not two measured runs. The
[architecture page](architecture.md#vehicle-signals-from-a-virtual-ecu) shows where these frames go next.

## Sources

Read at QEMU v9.2.4, Zephyr v4.5.0 and Linux v6.8.12.

| Step | Source |
|---|---|
| Driver register access | Zephyr `drivers/can/can_kvaser_pci.c` (`sys_in8`, `sys_out8`, `pcie_probe_iobar`) |
| Card BARs and SJA1000 region | QEMU `hw/net/can/can_kvaser_pci.c` (`memory_region_init_io`, `pci_register_bar`) |
| `OUT` translated to a helper call | QEMU `target/i386/tcg/translate.c` (`gen_helper_out_func`); `target/i386/tcg/sysemu/misc_helper.c` (`helper_outb`) |
| KVM I/O exit in QEMU | QEMU `accel/kvm/kvm-all.c` (`KVM_EXIT_IO`, `kvm_handle_io`) |
| KVM I/O exit in the kernel | Linux `arch/x86/kvm/svm/svm.c` (`io_interception`); `arch/x86/kvm/x86.c` (`kvm_fast_pio`, `emulator_pio_in_out`) |
| Big lock before device access | QEMU `system/physmem.c` (`prepare_mmio_access`) |
| SJA1000 send and interrupt | QEMU `hw/net/can/can_sja1000.c` (`can_bus_client_send`, `qemu_irq_raise`) |
| Bus and bridge | QEMU `net/can/can_core.c` (`can_bus_client_send`); `net/can/can_socketcan.c` (`write`, fd handler) |
| Interrupt routing | QEMU `hw/isa/lpc_ich9.c` (`ich9_lpc_set_irq`, `ich9_pirq_to_gsi`); `hw/i386/x86-common.c` (`gsi_handler`) |
| TCG interrupt delivery | QEMU `accel/tcg/tcg-accel-ops.c` (`tcg_handle_interrupt`); `accel/tcg/translator.c`; `accel/tcg/cpu-exec.c` |
| KVM interrupt delivery | QEMU `hw/i386/kvm/ioapic.c`; Linux `arch/x86/kvm/lapic.c` (`__apic_accept_irq`), `svm/svm.c` (`svm_deliver_interrupt`, `svm_inject_irq`) |
| Interrupt controller default | QEMU `hw/i386/pc_q35.c` (`default_kernel_irqchip_split`); `accel/kvm/kvm-all.c` |
| virtio CAN | QEMU `hw/virtio/virtio.c` (name table only); Zephyr `drivers/can/` (no virtio driver) |
